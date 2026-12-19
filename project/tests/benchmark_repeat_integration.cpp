#include "coordinator.grpc.pb.h"
#include "encoder.h"
#include <asio.hpp>
#include <grpcpp/grpcpp.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <spawn.h>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <vector>
#include <unistd.h>
#include <fcntl.h>

extern char **environ;
namespace {
void require(bool ok, const std::string &message)
{ if (!ok) throw std::runtime_error(message); }

// A controlled RPC fixture exercises the real CLI's stripe lifecycle, rounds,
// warmup exclusion and failure reporting. Real repair bytes are tested by the
// separate proxy/datanode integrations.
class Fixture final : public coordinator_proto::coordinatorService::Service {
public:
    std::atomic<int> set_calls{0}, single_calls{0}, multi_calls{0};
    std::atomic<int> fail_at{0}, warmup_calls{0};
    std::atomic<bool> omit_task_times{false}, omit_single_timing{false};
    std::atomic<size_t> received{0};
    std::mutex mutex;
    std::vector<int> stripes{7}, repaired;
    int upload_port = 0;
    grpc::Status sayHelloToCoordinator(grpc::ServerContext *,
        const coordinator_proto::RequestToCoordinator *, coordinator_proto::ReplyFromCoordinator *reply) override
    { reply->set_message("repeat benchmark fixture"); return grpc::Status::OK; }
    grpc::Status listStripes(grpc::ServerContext *, const coordinator_proto::RequestToCoordinator *,
                            coordinator_proto::RepStripeIds *reply) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (int id : stripes) reply->add_stripe_ids(id);
        return grpc::Status::OK;
    }
    grpc::Status uploadSetValue(grpc::ServerContext *, const coordinator_proto::RequestProxyIPPort *request,
                               coordinator_proto::ReplyProxyIPsPorts *reply) override
    {
        ++set_calls;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stripes.push_back(stripes.back() + 1);
        }
        const bool olrc_k96 = request->valuesizebytes() == 96 * 4096;
        const int k = olrc_k96 ? 96 : 64;
        const int z = olrc_k96 ? 7 : 5;
        const std::string code = olrc_k96 ? "OLRC" : "NLRC";
        const auto data = ECProject::get_data_block_num_per_group(k, 3, z, code);
        const auto global = ECProject::get_global_parity_block_num_per_group(k, 3, z, code);
        const auto local = ECProject::get_local_parity_block_num_per_group(k, 3, z, code);
        size_t total = 0;
        for (size_t i = 0; i < data.size(); ++i) {
            const size_t size = (data[i] + global[i] + local[i]) * 4096;
            reply->add_append_keys("fixture_" + std::to_string(i));
            reply->add_proxyips("127.0.0.1");
            reply->add_proxyports(upload_port);
            reply->add_node_slice_sizes(size);
            total += size;
        }
        reply->set_sum_append_size(total);
        return grpc::Status::OK;
    }
    grpc::Status checkCommitAbort(grpc::ServerContext *, const coordinator_proto::AskIfSuccess *,
                                 coordinator_proto::RepIfSuccess *reply) override
    { reply->set_ifcommit(true); return grpc::Status::OK; }
    grpc::Status result(int stripe, int call, coordinator_proto::RecoveryReply *reply)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            repaired.push_back(stripe);
        }
        if (call == fail_at.load())
            return grpc::Status(grpc::StatusCode::UNAVAILABLE, "injected repair failure");
        reply->set_custom_recovery_time(call <= warmup_calls.load() ? 100.0 : 0.01);
        return grpc::Status::OK;
    }
    grpc::Status customRecovery(grpc::ServerContext *, const coordinator_proto::CustomRecoveryRequest *request,
                                coordinator_proto::RecoveryReply *reply) override
    {
        const auto status = result(request->stripe_id(), ++single_calls, reply);
        if (status.ok() && !omit_single_timing) {
            reply->set_coefficient_solve_time(0.002);
            reply->set_avx2_encode_time(0.003);
        }
        return status;
    }
    grpc::Status customDoubleRecovery(grpc::ServerContext *,
        const coordinator_proto::CustomDoubleRecoveryRequest *request,
        coordinator_proto::RecoveryReply *reply) override
    {
        const int call = ++multi_calls;
        const auto status = result(request->stripe_id(), call, reply);
        if (status.ok() && !omit_task_times)
            for (int i = 0; i < request->tasks_size(); ++i)
                reply->add_custom_task_recovery_times(call <= warmup_calls.load()
                    ? 100.0 + i : (i == 0 ? 0.012 : 0.023));
        if (status.ok() && request->tasks_size() == 1) {
            reply->set_source_read_time(0.101);
            reply->set_coefficient_solve_time(0.202);
            reply->set_avx2_encode_time(0.303);
            for (int i = 0; i < request->tasks(0).failed_block_ids_size(); ++i)
                reply->add_per_output_write_back_times(0.404 + i * 0.101);
        }
        return status;
    }
    void reset(int warmup = 0, int failure = 0)
    {
        single_calls = 0; multi_calls = 0; warmup_calls = warmup; fail_at = failure;
        std::lock_guard<std::mutex> lock(mutex);
        repaired.clear();
    }
    void require_stripe(int stripe)
    {
        std::lock_guard<std::mutex> lock(mutex);
        require(!repaired.empty(), "no repair requests received");
        for (int id : repaired) require(id == stripe, "stripe changed between rounds");
    }
};
std::pair<int, std::string> run(const std::string &binary, const std::filesystem::path &directory,
                              const std::vector<std::string> &options, int k = 64)
{
    const auto output = directory / "output.txt";
    const auto config = (directory / "parameters.xml").string();
    std::vector<std::string> arguments{binary, std::to_string(k)};
    arguments.insert(arguments.end(), options.begin(), options.end());
    arguments.insert(arguments.end(), {"--config", config});
    std::vector<char *> argv;
    for (auto &argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, output.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
    pid_t child;
    const int spawned = posix_spawn(&child, binary.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    require(spawned == 0, "cannot launch real repair_benchmark");
    int status;
    require(waitpid(child, &status, 0) == child, "cannot wait for benchmark");
    std::ifstream file(output);
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128, text};
}
} // namespace

int main(int argc, char **argv)
{
    const auto directory = std::filesystem::temp_directory_path() /
        ("hlrc-repeat-benchmark-" + std::to_string(::getpid()));
    try {
        require(argc == 2, "expected repair_benchmark binary path");
        require(std::filesystem::create_directory(directory), "fixture directory exists");
        auto *fixture = new Fixture;
        asio::io_context io;
        auto *acceptor = new asio::ip::tcp::acceptor(io,
            {asio::ip::make_address("127.0.0.1"), 0});
        fixture->upload_port = acceptor->local_endpoint().port();
        std::thread([fixture, acceptor, &io] {
            for (;;) {
                asio::ip::tcp::socket socket(io);
                acceptor->accept(socket);
                char buffer[65536]; asio::error_code error;
                for (;;) {
                    const size_t count = socket.read_some(asio::buffer(buffer), error);
                    fixture->received.fetch_add(count);
                    if (error) break;
                }
            }
        }).detach();
        grpc::ServerBuilder builder;
        int port = 0;
        builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
        builder.RegisterService(fixture);
        auto server = builder.BuildAndStart();
        require(server != nullptr, "fixture RPC server failed");
        auto write_config = [&](const std::string &code, int z, int k = 64) {
            std::ofstream config(directory / "parameters.xml");
            config << "<Configuration><AlignedSize>4096</AlignedSize><UnitSize>4096</UnitSize>"
                   << "<BlockSize>4096</BlockSize><CoordinatorIP>127.0.0.1</CoordinatorIP>"
                   << "<CoordinatorPort>" << port << "</CoordinatorPort><ClientIP>127.0.0.1</ClientIP>"
                   << "<AppendMode>UNILRC_MODE</AppendMode><CodeType>" << code << "</CodeType>"
                   << "<k>" << k << "</k><r>" << (code == "HLRC" ? 2 : 3) << "</r><z>" << z
                   << "</z><NodeNum>160</NodeNum></Configuration>";
        };
        write_config("NLRC", 5);
        fixture->reset(2);
        auto first = run(argv[1], directory, {"single", "--repeat", "3", "--warmup", "1"});
        require(first.first == 0, first.second);
        require(fixture->set_calls == 1 && fixture->single_calls == 8, "new stripe was not created exactly once");
        fixture->require_stripe(8);
        size_t timing_count = 0;
        for (size_t pos = 0; (pos = first.second.find("Single-block decode timing [", pos))
                              != std::string::npos; ++pos)
            ++timing_count;
        require(timing_count == 6, "warmup leaked into single-block timing: " + first.second);
        require(first.second.find("success=3/3 min=0.01 median=0.01 p95=0.01 max=0.01 s") != std::string::npos,
                "warmup contaminated measured statistics: " + first.second);
        std::cout << "PASS: one set, one fixed stripe, 3 measured rounds, warmup excluded" << std::endl;

        fixture->reset();
        auto reused = run(argv[1], directory, {"single", "--stripe-id", "8", "--repeat", "2"});
        require(reused.first == 0, reused.second);
        require(fixture->set_calls == 1 && fixture->single_calls == 4, "existing stripe triggered set or wrong rounds");
        fixture->require_stripe(8);
        std::cout << "PASS: existing stripe reused across CLI processes without another set" << std::endl;

        fixture->reset();
        auto absent = run(argv[1], directory, {"single", "--stripe-id", "999"});
        require(absent.first != 0 && fixture->set_calls == 1 && fixture->single_calls == 0,
                "missing stripe was silently created or repaired");
        fixture->reset(2);
        auto multi = run(argv[1], directory, {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(multi.first == 0, multi.second);
        require(fixture->multi_calls == 6 && fixture->set_calls == 1, "multi repair round count changed");
        fixture->require_stripe(8);
        std::cout << "PASS: repeated multi-block cases keep fixed stripe; missing stripe rejected" << std::endl;

        fixture->reset(2, 1);
        auto warmup_failure = run(argv[1], directory, {"single", "--stripe-id", "8", "--repeat", "3", "--warmup", "1"});
        require(warmup_failure.first != 0 && fixture->single_calls == 1 &&
                warmup_failure.second.find("Measured round") == std::string::npos &&
                warmup_failure.second.find("Single-block decode timing [") == std::string::npos,
                "warmup failure was ignored or reported as a measured sample");
        fixture->reset(0, 1);
        auto failure = run(argv[1], directory, {"single", "--stripe-id", "8", "--repeat", "3"});
        require(failure.first != 0 && fixture->single_calls == 6 &&
                failure.second.find("success=2/3") != std::string::npos, "failed repair counted as successful sample");
        require(failure.second.find("Single-block decode timing [NLRC] L0, round=1, source_blocks=22, "
                                    "block_size_bytes=4096: status=repair_failed\n") != std::string::npos,
                "failed decode must be reported without throughput: " + failure.second);
        require(fixture->set_calls == 1, "unexpected additional stripe creation");
        std::cout << "PASS: warmup abort and measured failure counts remain explicit" << std::endl;

        write_config("HLRC", 6);
        fixture->reset(8);
        auto hlrc_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(hlrc_timed.first == 0 && fixture->multi_calls == 24, hlrc_timed.second);
        const std::vector<std::pair<std::string, std::string>> hlrc_timed_cases = {
            {"L1+L3", "L1,L3"}, {"L0+L1", "L0,L1"}, {"L0+L2", "L0,L2"},
            {"L1+U1", "L1,U1"}, {"L0+U1", "L0,U1"}, {"U0+U1", "U0,U1"},
        };
        for (const auto &[case_name, task_names] : hlrc_timed_cases) {
            const auto separator = task_names.find(',');
            const auto first_task = task_names.substr(0, separator);
            const auto second_task = task_names.substr(separator + 1);
            require(hlrc_timed.second.find("Task result [HLRC] " + case_name + "/" +
                        first_task + ": 0.012 s") != std::string::npos,
                    "missing HLRC first task timing: " + hlrc_timed.second);
            require(hlrc_timed.second.find("Task result [HLRC] " + case_name + "/" +
                        second_task + ": 0.023 s") != std::string::npos,
                    "missing HLRC second task timing: " + hlrc_timed.second);
            require(hlrc_timed.second.find("Result [HLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "HLRC case must report sum and wall time: " + hlrc_timed.second);
            require(hlrc_timed.second.find("Summary [HLRC] " + case_name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "HLRC sum statistics are wrong: " + hlrc_timed.second);
        }
        require(hlrc_timed.second.find("Result [HLRC] L1+U0: 0.01 s") != std::string::npos,
                "HLRC L1+U0 shared task must keep end-to-end time: " + hlrc_timed.second);
        require(hlrc_timed.second.find("Result [HLRC] G0+L0: 0.01 s") != std::string::npos,
                "HLRC G0+L0 shared task must keep end-to-end time: " + hlrc_timed.second);

        fixture->reset(8);
        auto hlrc_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(hlrc_triple_timed.first == 0 && fixture->multi_calls == 24,
                hlrc_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>> hlrc_triple_cases = {
            {"L0+L3+U0", {"U0+L0", "L3"}},
            {"L0+L2+U0", {"U0+L0", "L2"}},
            {"L0+L1+L3", {"L0", "L1", "L3"}},
            {"L0+L1+L2", {"L0", "L1", "L2"}},
            {"L0+U0+U1", {"U0+L0", "U1"}},
            {"L0+L1+U1", {"L0", "L1", "U1"}},
        };
        for (const auto &[case_name, task_names] : hlrc_triple_cases) {
            for (size_t i = 0; i < task_names.size(); ++i) {
                const std::string expected_time = i == 0 ? "0.012" : "0.023";
                require(hlrc_triple_timed.second.find("Task result [HLRC] " + case_name + "/" +
                            task_names[i] + ": " + expected_time + " s") != std::string::npos,
                        "missing HLRC triple task timing: " + hlrc_triple_timed.second);
            }
            const std::string sum = task_names.size() == 2 ? "0.035" : "0.058";
            require(hlrc_triple_timed.second.find("Result [HLRC] " + case_name + ": " + sum +
                        " s (sum; wall=0.01 s)") != std::string::npos,
                    "HLRC triple case must report sum and wall time: " + hlrc_triple_timed.second);
        }
        require(hlrc_triple_timed.second.find("Result [HLRC] L0+L1+U0: 0.01 s")
                    != std::string::npos,
                "HLRC L0+L1+U0 shared task must keep end-to-end time: " +
                    hlrc_triple_timed.second);
        require(hlrc_triple_timed.second.find("Result [HLRC] G0+G1+L1: 0.01 s")
                    != std::string::npos,
                "HLRC G0+G1+L1 shared task must keep end-to-end time: " +
                    hlrc_triple_timed.second);

        fixture->reset(4);
        auto hlrc_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(hlrc_quadruple_timed.first == 0 && fixture->multi_calls == 12,
                hlrc_quadruple_timed.second);
        const std::vector<std::pair<std::string, std::string>> hlrc_quadruple_cases = {
            {"L0+L1+L3+U0", "L3"}, {"L0+L1+L2+U0", "L2"},
            {"L0+L1+U0+U1", "U1"},
        };
        for (const auto &[case_name, second_task] : hlrc_quadruple_cases) {
            require(hlrc_quadruple_timed.second.find("Task result [HLRC] " + case_name +
                        "/U0+L0+L1: 0.012 s") != std::string::npos,
                    "missing HLRC shared triple-output timing: " + hlrc_quadruple_timed.second);
            require(hlrc_quadruple_timed.second.find("Task result [HLRC] " + case_name + "/" +
                        second_task + ": 0.023 s") != std::string::npos,
                    "missing HLRC independent task timing: " + hlrc_quadruple_timed.second);
            require(hlrc_quadruple_timed.second.find("Result [HLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "HLRC quadruple case must report sum and wall time: " +
                        hlrc_quadruple_timed.second);
            require(hlrc_quadruple_timed.second.find("Summary [HLRC] " + case_name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "HLRC quadruple sum statistics are wrong: " +
                        hlrc_quadruple_timed.second);
        }
        require(hlrc_quadruple_timed.second.find("Result [HLRC] G0+G1+L1+L3: 0.01 s")
                    != std::string::npos,
                "HLRC global quadruple must keep end-to-end time: " +
                    hlrc_quadruple_timed.second);

        write_config("HLRC", 8, 96);
        fixture->reset(8);
        auto hlrc_k96_double_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(hlrc_k96_double_timed.first == 0 && fixture->multi_calls == 24,
                hlrc_k96_double_timed.second);
        const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>
            hlrc_k96_double_cases = {
                {"L1+L2", {"L1", "L2"}}, {"L0+L1", {"L0", "L1"}},
                {"L0+L3", {"L0", "L3"}}, {"L4+U0", {"L4", "U0"}},
                {"L3+U0", {"L3", "U0"}}, {"U0+U1", {"U0", "U1"}},
            };
        for (const auto &[case_name, tasks] : hlrc_k96_double_cases) {
            require(hlrc_k96_double_timed.second.find("Task result [HLRC] " + case_name +
                        "/" + tasks.first + ": 0.012 s") != std::string::npos,
                    "missing HLRC k96 first task timing: " + hlrc_k96_double_timed.second);
            require(hlrc_k96_double_timed.second.find("Task result [HLRC] " + case_name +
                        "/" + tasks.second + ": 0.023 s") != std::string::npos,
                    "missing HLRC k96 second task timing: " + hlrc_k96_double_timed.second);
            require(hlrc_k96_double_timed.second.find("Result [HLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "HLRC k96 double must report sum and wall time: " +
                        hlrc_k96_double_timed.second);
        }
        for (const std::string case_name : {"L1+U0", "G0+L0"})
            require(hlrc_k96_double_timed.second.find("Result [HLRC] " + case_name +
                        ": 0.01 s") != std::string::npos,
                    "HLRC k96 shared task must keep end-to-end time: " +
                        hlrc_k96_double_timed.second);

        fixture->reset(10);
        auto hlrc_k96_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(hlrc_k96_triple_timed.first == 0 && fixture->multi_calls == 30,
                hlrc_k96_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            hlrc_k96_triple_cases = {
                {"L1+L2+L4", {"L1", "L2", "L4"}},
                {"L0+L1+L2", {"L0", "L1", "L2"}},
                {"L0+L1+L3", {"L0", "L1", "L3"}},
                {"L1+L4+U0", {"U0+L1", "L4"}},
                {"L1+L3+U0", {"U0+L1", "L3"}},
                {"L1+L2+U1", {"L1", "L2", "U1"}},
                {"L0+L1+U1", {"L0", "L1", "U1"}},
                {"L1+U0+U1", {"U0+L1", "U1"}},
            };
        for (const auto &[case_name, tasks] : hlrc_k96_triple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(hlrc_k96_triple_timed.second.find("Task result [HLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing HLRC k96 triple task timing: " +
                            hlrc_k96_triple_timed.second);
            }
            const std::string sum = tasks.size() == 2 ? "0.035" : "0.058";
            require(hlrc_k96_triple_timed.second.find("Result [HLRC] " + case_name +
                        ": " + sum + " s (sum; wall=0.01 s)") != std::string::npos,
                    "HLRC k96 triple must report sum and wall time: " +
                        hlrc_k96_triple_timed.second);
        }
        for (const std::string case_name : {"L1+L2+U0", "G0+G1+L1"})
            require(hlrc_k96_triple_timed.second.find("Result [HLRC] " + case_name +
                        ": 0.01 s") != std::string::npos,
                    "HLRC k96 shared triple must keep end-to-end time: " +
                        hlrc_k96_triple_timed.second);

        fixture->reset(10);
        auto hlrc_k96_quadruple_timed = run(argv[1], directory, {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(hlrc_k96_quadruple_timed.first == 0 && fixture->multi_calls == 30, hlrc_k96_quadruple_timed.second);
        const std::vector<std::pair<std::string,std::vector<std::string>>> hlrc_k96_quadruple_cases={
          {"L1+L2+L4+U0",{"U0+L1+L2","L4"}},{"L1+L2+L4+L5",{"L1","L2","L4","L5"}},
          {"L0+L1+L2+L4",{"L0","L1","L2","L4"}},{"L0+L1+L2+L3",{"L0","L1","L2","L3"}},
          {"L1+L4+L5+U0",{"U0+L1","L4","L5"}},{"L1+L3+L4+U0",{"U0+L1","L3","L4"}},
          {"L1+L4+U0+U1",{"U0+L1","U1+L4"}},{"L0+L1+L2+U1",{"L0","L1","L2","U1"}}};
        for(const auto &[case_name,tasks]:hlrc_k96_quadruple_cases){for(size_t i=0;i<tasks.size();++i){const std::string t=i==0?"0.012":"0.023";require(hlrc_k96_quadruple_timed.second.find("Task result [HLRC] "+case_name+"/"+tasks[i]+": "+t+" s")!=std::string::npos,"missing HLRC k96 quadruple task timing: "+hlrc_k96_quadruple_timed.second);}const std::string sum=tasks.size()==2?"0.035":tasks.size()==3?"0.058":"0.081";require(hlrc_k96_quadruple_timed.second.find("Result [HLRC] "+case_name+": "+sum+" s (sum; wall=0.01 s)")!=std::string::npos,"HLRC k96 quadruple sum missing: "+hlrc_k96_quadruple_timed.second);}
        for(const std::string name:{"L0+L1+L2+U0","G0+G1+L1+L2"})require(hlrc_k96_quadruple_timed.second.find("Result [HLRC] "+name+": 0.01 s")!=std::string::npos,"HLRC k96 shared quadruple timing missing: "+hlrc_k96_quadruple_timed.second);

        write_config("HLRC", 10, 128);
        fixture->reset(8);
        auto hlrc_k128_double_timed = run(argv[1], directory, {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(hlrc_k128_double_timed.first == 0 && fixture->multi_calls == 24, hlrc_k128_double_timed.second);
        const std::vector<std::pair<std::string,std::pair<std::string,std::string>>> hlrc_k128_double_cases={
          {"L1+L2",{"L1","L2"}},{"L0+L1",{"L0","L1"}},{"L0+L4",{"L0","L4"}},
          {"L5+U0",{"L5","U0"}},{"L4+U0",{"L4","U0"}},{"U0+U1",{"U0","U1"}}};
        for(const auto &[case_name,tasks]:hlrc_k128_double_cases){
          require(hlrc_k128_double_timed.second.find("Task result [HLRC] "+case_name+"/"+tasks.first+": 0.012 s")!=std::string::npos,"missing HLRC k128 first task timing: "+hlrc_k128_double_timed.second);
          require(hlrc_k128_double_timed.second.find("Task result [HLRC] "+case_name+"/"+tasks.second+": 0.023 s")!=std::string::npos,"missing HLRC k128 second task timing: "+hlrc_k128_double_timed.second);
          require(hlrc_k128_double_timed.second.find("Result [HLRC] "+case_name+": 0.035 s (sum; wall=0.01 s)")!=std::string::npos,"HLRC k128 double sum missing: "+hlrc_k128_double_timed.second);}
        for(const std::string name:{"L1+U0","G0+L0"})require(hlrc_k128_double_timed.second.find("Result [HLRC] "+name+": 0.01 s")!=std::string::npos,"HLRC k128 shared timing missing: "+hlrc_k128_double_timed.second);

        fixture->reset(10);
        auto hlrc_k128_triple_timed=run(argv[1],directory,{"triple","--stripe-id","8","--repeat","2","--warmup","1"},128);
        require(hlrc_k128_triple_timed.first==0&&fixture->multi_calls==30,hlrc_k128_triple_timed.second);
        const std::vector<std::pair<std::string,std::vector<std::string>>> hlrc_k128_triple_cases={
          {"L1+L2+L3",{"L1","L2","L3"}},{"L0+L1+L2",{"L0","L1","L2"}},{"L0+L1+L4",{"L0","L1","L4"}},
          {"L1+L5+U0",{"U0+L1","L5"}},{"L1+L4+U0",{"U0+L1","L4"}},{"L5+L6+U0",{"L5","L6","U0"}},
          {"L4+L5+U0",{"L4","L5","U0"}},{"L1+U0+U1",{"U0+L1","U1"}}};
        for(const auto &[name,tasks]:hlrc_k128_triple_cases){for(size_t i=0;i<tasks.size();++i){const std::string t=i==0?"0.012":"0.023";require(hlrc_k128_triple_timed.second.find("Task result [HLRC] "+name+"/"+tasks[i]+": "+t+" s")!=std::string::npos,"missing HLRC k128 triple task timing: "+hlrc_k128_triple_timed.second);}const std::string sum=tasks.size()==2?"0.035":"0.058";require(hlrc_k128_triple_timed.second.find("Result [HLRC] "+name+": "+sum+" s (sum; wall=0.01 s)")!=std::string::npos,"HLRC k128 triple sum missing: "+hlrc_k128_triple_timed.second);}
        for(const std::string name:{"L1+L2+U0","G0+G1+L1"})require(hlrc_k128_triple_timed.second.find("Result [HLRC] "+name+": 0.01 s")!=std::string::npos,"HLRC k128 shared triple timing missing: "+hlrc_k128_triple_timed.second);

        fixture->reset(12);
        auto hlrc_k128_quadruple_timed=run(argv[1],directory,{"quadruple","--stripe-id","8","--repeat","2","--warmup","1"},128);
        require(hlrc_k128_quadruple_timed.first==0&&fixture->multi_calls==36,hlrc_k128_quadruple_timed.second);
        const std::vector<std::pair<std::string,std::vector<std::string>>> hlrc_k128_quadruple_cases={{"L1+L2+L3+L5",{"L1","L2","L3","L5"}},{"L0+L1+L2+L3",{"L0","L1","L2","L3"}},{"L0+L1+L2+L4",{"L0","L1","L2","L4"}},{"L1+L2+L5+U0",{"U0+L1+L2","L5"}},{"L1+L2+L4+U0",{"U0+L1+L2","L4"}},{"L1+L5+L6+U0",{"U0+L1","L5","L6"}},{"L1+L4+L5+U0",{"U0+L1","L4","L5"}},{"L5+L6+L7+U0",{"L5","L6","L7","U0"}},{"L4+L5+L6+U0",{"L4","L5","L6","U0"}},{"L1+L5+U0+U1",{"U0+L1","U1+L5"}}};
        for(const auto &[name,tasks]:hlrc_k128_quadruple_cases){for(size_t i=0;i<tasks.size();++i){const std::string tm=i==0?"0.012":"0.023";require(hlrc_k128_quadruple_timed.second.find("Task result [HLRC] "+name+"/"+tasks[i]+": "+tm+" s")!=std::string::npos,"missing HLRC k128 quadruple task timing: "+hlrc_k128_quadruple_timed.second);}const std::string sum=tasks.size()==2?"0.035":tasks.size()==3?"0.058":"0.081";require(hlrc_k128_quadruple_timed.second.find("Result [HLRC] "+name+": "+sum+" s (sum; wall=0.01 s)")!=std::string::npos,"HLRC k128 quadruple sum missing: "+hlrc_k128_quadruple_timed.second);}
        for(const std::string name:{"L1+L2+L3+U0","G0+G1+L1+L2"})require(hlrc_k128_quadruple_timed.second.find("Result [HLRC] "+name+": 0.01 s")!=std::string::npos,"HLRC k128 shared quadruple timing missing: "+hlrc_k128_quadruple_timed.second);

        write_config("AzureLRC", 3);
        fixture->reset(3);
        auto azure_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(azure_timed.first == 0 && fixture->multi_calls == 9, azure_timed.second);
        for (const std::string name : {"L0+L1/L0", "L0+L2/L0"})
            require(azure_timed.second.find("Task result [AzureLRC] " + name + ": 0.012 s")
                        != std::string::npos,
                    "missing AzureLRC first task timing: " + azure_timed.second);
        for (const std::string name : {"L0+L1/L1", "L0+L2/L2"})
            require(azure_timed.second.find("Task result [AzureLRC] " + name + ": 0.023 s")
                        != std::string::npos,
                    "missing AzureLRC second task timing: " + azure_timed.second);
        for (const std::string name : {"L0+L1", "L0+L2"}) {
            require(azure_timed.second.find("Result [AzureLRC] " + name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "AzureLRC case must report sum and wall time: " + azure_timed.second);
            require(azure_timed.second.find("Summary [AzureLRC] " + name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "AzureLRC sum statistics are wrong: " + azure_timed.second);
        }
        require(azure_timed.second.find("Result [AzureLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "AzureLRC shared global task must keep end-to-end time: " + azure_timed.second);

        write_config("AzureLRC", 4, 96);
        fixture->reset(2);
        auto azure_k96_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(azure_k96_timed.first == 0 && fixture->multi_calls == 6,
                azure_k96_timed.second);
        require(azure_k96_timed.second.find(
                    "Task result [AzureLRC] L0+L1/L0: 0.012 s") != std::string::npos,
                "missing AzureLRC k96 L0 timing: " + azure_k96_timed.second);
        require(azure_k96_timed.second.find(
                    "Task result [AzureLRC] L0+L1/L1: 0.023 s") != std::string::npos,
                "missing AzureLRC k96 L1 timing: " + azure_k96_timed.second);
        require(azure_k96_timed.second.find(
                    "Result [AzureLRC] L0+L1: 0.035 s (sum; wall=0.01 s)")
                    != std::string::npos,
                "AzureLRC k96 L0+L1 must report sum and wall time: " +
                    azure_k96_timed.second);
        require(azure_k96_timed.second.find(
                    "Summary [AzureLRC] L0+L1: success=2/2 min=0.035 median=0.035 "
                    "p95=0.035 max=0.035 s") != std::string::npos,
                "AzureLRC k96 sum statistics are wrong: " + azure_k96_timed.second);
        require(azure_k96_timed.second.find("Result [AzureLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "AzureLRC k96 G0+G1 must keep end-to-end time: " +
                    azure_k96_timed.second);

        fixture->reset(2);
        auto azure_k96_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(azure_k96_triple_timed.first == 0 && fixture->multi_calls == 6,
                azure_k96_triple_timed.second);
        const std::vector<std::pair<std::string, std::string>> azure_k96_triple_tasks = {
            {"L0", "0.012"}, {"L1", "0.023"}, {"L2", "0.023"},
        };
        for (const auto &[task_name, task_time] : azure_k96_triple_tasks)
            require(azure_k96_triple_timed.second.find(
                        "Task result [AzureLRC] L0+L1+L2/" + task_name + ": " +
                        task_time + " s") != std::string::npos,
                    "missing AzureLRC k96 triple task timing: " +
                        azure_k96_triple_timed.second);
        require(azure_k96_triple_timed.second.find(
                    "Result [AzureLRC] L0+L1+L2: 0.058 s (sum; wall=0.01 s)")
                    != std::string::npos,
                "AzureLRC k96 local triple must report sum and wall time: " +
                    azure_k96_triple_timed.second);
        require(azure_k96_triple_timed.second.find(
                    "Summary [AzureLRC] L0+L1+L2: success=2/2 min=0.058 median=0.058 "
                    "p95=0.058 max=0.058 s") != std::string::npos,
                "AzureLRC k96 triple sum statistics are wrong: " +
                    azure_k96_triple_timed.second);
        require(azure_k96_triple_timed.second.find(
                    "Result [AzureLRC] G0+G1+G2: 0.01 s") != std::string::npos,
                "AzureLRC k96 global triple must keep end-to-end time: " +
                    azure_k96_triple_timed.second);

        write_config("AzureLRC", 5, 128);
        fixture->reset(4);
        auto azure_k128_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(azure_k128_timed.first == 0 && fixture->multi_calls == 12,
                azure_k128_timed.second);
        const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>
            azure_k128_cases = {
                {"L0+L1", {"L0", "L1"}}, {"L0+L2", {"L0", "L2"}},
                {"L2+L3", {"L2", "L3"}},
            };
        for (const auto &[case_name, tasks] : azure_k128_cases) {
            require(azure_k128_timed.second.find("Task result [AzureLRC] " + case_name + "/" +
                        tasks.first + ": 0.012 s") != std::string::npos,
                    "missing AzureLRC k128 first task timing: " + azure_k128_timed.second);
            require(azure_k128_timed.second.find("Task result [AzureLRC] " + case_name + "/" +
                        tasks.second + ": 0.023 s") != std::string::npos,
                    "missing AzureLRC k128 second task timing: " + azure_k128_timed.second);
            require(azure_k128_timed.second.find("Result [AzureLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "AzureLRC k128 case must report sum and wall time: " +
                        azure_k128_timed.second);
            require(azure_k128_timed.second.find("Summary [AzureLRC] " + case_name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "AzureLRC k128 sum statistics are wrong: " + azure_k128_timed.second);
        }
        require(azure_k128_timed.second.find("Result [AzureLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "AzureLRC k128 G0+G1 must keep end-to-end time: " +
                    azure_k128_timed.second);

        fixture->reset(4);
        auto azure_k128_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(azure_k128_triple_timed.first == 0 && fixture->multi_calls == 12,
                azure_k128_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            azure_k128_triple_cases = {
                {"L0+L1+L2", {"L0", "L1", "L2"}},
                {"L1+L2+L3", {"L1", "L2", "L3"}},
                {"L2+L3+L4", {"L2", "L3", "L4"}},
            };
        for (const auto &[case_name, tasks] : azure_k128_triple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(azure_k128_triple_timed.second.find("Task result [AzureLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing AzureLRC k128 triple task timing: " +
                            azure_k128_triple_timed.second);
            }
            require(azure_k128_triple_timed.second.find("Result [AzureLRC] " + case_name +
                        ": 0.058 s (sum; wall=0.01 s)") != std::string::npos,
                    "AzureLRC k128 triple must report sum and wall time: " +
                        azure_k128_triple_timed.second);
            require(azure_k128_triple_timed.second.find("Summary [AzureLRC] " + case_name +
                        ": success=2/2 min=0.058 median=0.058 p95=0.058 max=0.058 s")
                        != std::string::npos,
                    "AzureLRC k128 triple sum statistics are wrong: " +
                        azure_k128_triple_timed.second);
        }
        require(azure_k128_triple_timed.second.find(
                    "Result [AzureLRC] G0+G1+G2: 0.01 s") != std::string::npos,
                "AzureLRC k128 global triple must keep end-to-end time: " +
                    azure_k128_triple_timed.second);

        fixture->reset(3);
        auto azure_k128_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(azure_k128_quadruple_timed.first == 0 && fixture->multi_calls == 9,
                azure_k128_quadruple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            azure_k128_quadruple_cases = {
                {"L0+L1+L2+L3", {"L0", "L1", "L2", "L3"}},
                {"L1+L2+L3+L4", {"L1", "L2", "L3", "L4"}},
            };
        for (const auto &[case_name, tasks] : azure_k128_quadruple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(azure_k128_quadruple_timed.second.find("Task result [AzureLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing AzureLRC k128 quadruple task timing: " +
                            azure_k128_quadruple_timed.second);
            }
            require(azure_k128_quadruple_timed.second.find("Result [AzureLRC] " + case_name +
                        ": 0.081 s (sum; wall=0.01 s)") != std::string::npos,
                    "AzureLRC k128 quadruple must report sum and wall time: " +
                        azure_k128_quadruple_timed.second);
            require(azure_k128_quadruple_timed.second.find("Summary [AzureLRC] " + case_name +
                        ": success=2/2 min=0.081 median=0.081 p95=0.081 max=0.081 s")
                        != std::string::npos,
                    "AzureLRC k128 quadruple sum statistics are wrong: " +
                        azure_k128_quadruple_timed.second);
        }
        require(azure_k128_quadruple_timed.second.find(
                    "Result [AzureLRC] G0+G1+G2+L0: 0.01 s") != std::string::npos,
                "AzureLRC k128 global quadruple must keep end-to-end time: " +
                    azure_k128_quadruple_timed.second);

        write_config("OptimalLRC", 4, 96);
        fixture->reset(2);
        auto optimal_k96_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(optimal_k96_timed.first == 0 && fixture->multi_calls == 6,
                optimal_k96_timed.second);
        require(optimal_k96_timed.second.find(
                    "Task result [OptimalLRC] L0+L1/L0: 0.012 s") != std::string::npos,
                "missing OptimalLRC k96 L0 timing: " + optimal_k96_timed.second);
        require(optimal_k96_timed.second.find(
                    "Task result [OptimalLRC] L0+L1/L1: 0.023 s") != std::string::npos,
                "missing OptimalLRC k96 L1 timing: " + optimal_k96_timed.second);
        require(optimal_k96_timed.second.find(
                    "Result [OptimalLRC] L0+L1: 0.035 s (sum; wall=0.01 s)")
                    != std::string::npos,
                "OptimalLRC k96 L0+L1 must report sum and wall time: " +
                    optimal_k96_timed.second);
        require(optimal_k96_timed.second.find(
                    "Summary [OptimalLRC] L0+L1: success=2/2 min=0.035 median=0.035 "
                    "p95=0.035 max=0.035 s") != std::string::npos,
                "OptimalLRC k96 sum statistics are wrong: " + optimal_k96_timed.second);
        require(optimal_k96_timed.second.find("Result [OptimalLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "OptimalLRC k96 G0+G1 must keep end-to-end time: " +
                    optimal_k96_timed.second);

        fixture->reset(2);
        auto optimal_k96_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(optimal_k96_triple_timed.first == 0 && fixture->multi_calls == 6,
                optimal_k96_triple_timed.second);
        const std::vector<std::pair<std::string, std::string>> optimal_k96_triple_tasks = {
            {"L0", "0.012"}, {"L1", "0.023"}, {"L2", "0.023"},
        };
        for (const auto &[task_name, task_time] : optimal_k96_triple_tasks)
            require(optimal_k96_triple_timed.second.find(
                        "Task result [OptimalLRC] L0+L1+L2/" + task_name + ": " +
                        task_time + " s") != std::string::npos,
                    "missing OptimalLRC k96 triple task timing: " +
                        optimal_k96_triple_timed.second);
        require(optimal_k96_triple_timed.second.find(
                    "Result [OptimalLRC] L0+L1+L2: 0.058 s (sum; wall=0.01 s)")
                    != std::string::npos,
                "OptimalLRC k96 local triple must report sum and wall time: " +
                    optimal_k96_triple_timed.second);
        require(optimal_k96_triple_timed.second.find(
                    "Summary [OptimalLRC] L0+L1+L2: success=2/2 min=0.058 median=0.058 "
                    "p95=0.058 max=0.058 s") != std::string::npos,
                "OptimalLRC k96 triple sum statistics are wrong: " +
                    optimal_k96_triple_timed.second);
        require(optimal_k96_triple_timed.second.find(
                    "Result [OptimalLRC] G0+G1+G2: 0.01 s") != std::string::npos,
                "OptimalLRC k96 global triple must keep end-to-end time: " +
                    optimal_k96_triple_timed.second);

        write_config("OptimalLRC", 5, 128);
        fixture->reset(4);
        auto optimal_k128_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(optimal_k128_timed.first == 0 && fixture->multi_calls == 12,
                optimal_k128_timed.second);
        for (const std::string case_name : {"L0+L1", "L0+L2", "L2+L3", "G0+G1"}) {
            require(optimal_k128_timed.second.find("Result [OptimalLRC] " + case_name +
                        ": 0.01 s") != std::string::npos,
                    "OptimalLRC k128 shared task must report wall time: " +
                        optimal_k128_timed.second);
            require(optimal_k128_timed.second.find("Result [OptimalLRC] " + case_name +
                        ": 0.012 s (sum;") == std::string::npos,
                    "OptimalLRC k128 shared task must not sum per-task time: " +
                        optimal_k128_timed.second);
            require(optimal_k128_timed.second.find("Summary [OptimalLRC] " + case_name +
                        ": success=2/2 min=0.01 median=0.01 p95=0.01 max=0.01 s")
                        != std::string::npos,
                    "OptimalLRC k128 wall-time statistics are wrong: " +
                        optimal_k128_timed.second);
        }

        fixture->reset(4);
        auto optimal_k128_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(optimal_k128_triple_timed.first == 0 && fixture->multi_calls == 12,
                optimal_k128_triple_timed.second);
        for (const std::string case_name :
             {"L0+L1+L2", "L1+L2+L3", "L2+L3+L4", "G0+G1+G2"}) {
            require(optimal_k128_triple_timed.second.find(
                        "Result [OptimalLRC] " + case_name + ": 0.01 s")
                        != std::string::npos,
                    "OptimalLRC k128 shared triple task must report wall time: " +
                        optimal_k128_triple_timed.second);
            require(optimal_k128_triple_timed.second.find(
                        "Result [OptimalLRC] " + case_name + ": 0.012 s (sum;")
                        == std::string::npos,
                    "OptimalLRC k128 shared triple task must not sum per-task time: " +
                        optimal_k128_triple_timed.second);
            require(optimal_k128_triple_timed.second.find(
                        "Summary [OptimalLRC] " + case_name +
                        ": success=2/2 min=0.01 median=0.01 p95=0.01 max=0.01 s")
                        != std::string::npos,
                    "OptimalLRC k128 triple wall-time statistics are wrong: " +
                        optimal_k128_triple_timed.second);
        }

        fixture->reset(3);
        auto optimal_k128_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(optimal_k128_quadruple_timed.first == 0 && fixture->multi_calls == 9,
                optimal_k128_quadruple_timed.second);
        for (const std::string case_name :
             {"L0+L1+L2+L3", "L1+L2+L3+L4", "G0+G1+G2+L0"}) {
            require(optimal_k128_quadruple_timed.second.find(
                        "Result [OptimalLRC] " + case_name + ": 0.01 s")
                        != std::string::npos,
                    "OptimalLRC k128 shared quadruple task must report wall time: " +
                        optimal_k128_quadruple_timed.second);
            require(optimal_k128_quadruple_timed.second.find(
                        "Result [OptimalLRC] " + case_name + ": 0.012 s (sum;")
                        == std::string::npos,
                    "OptimalLRC k128 shared quadruple task must not sum per-task time: " +
                        optimal_k128_quadruple_timed.second);
            require(optimal_k128_quadruple_timed.second.find(
                        "Summary [OptimalLRC] " + case_name +
                        ": success=2/2 min=0.01 median=0.01 p95=0.01 max=0.01 s")
                        != std::string::npos,
                    "OptimalLRC k128 quadruple wall-time statistics are wrong: " +
                        optimal_k128_quadruple_timed.second);
        }

        write_config("NLRC", 7, 96);
        fixture->reset(5);
        auto nlrc_k96_double_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(nlrc_k96_double_timed.first == 0 && fixture->multi_calls == 15,
                nlrc_k96_double_timed.second);
        const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>
            nlrc_k96_cases = {
                {"L0+L2", {"L0", "L2"}}, {"L2+L4", {"L2", "L4"}},
            };
        for (const auto &[case_name, tasks] : nlrc_k96_cases) {
            require(nlrc_k96_double_timed.second.find("Task result [NLRC] " + case_name +
                        "/" + tasks.first + ": 0.012 s") != std::string::npos,
                    "missing NLRC k96 first task timing: " + nlrc_k96_double_timed.second);
            require(nlrc_k96_double_timed.second.find("Task result [NLRC] " + case_name +
                        "/" + tasks.second + ": 0.023 s") != std::string::npos,
                    "missing NLRC k96 second task timing: " + nlrc_k96_double_timed.second);
            require(nlrc_k96_double_timed.second.find("Result [NLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC k96 case must report sum and wall time: " +
                        nlrc_k96_double_timed.second);
            require(nlrc_k96_double_timed.second.find("Summary [NLRC] " + case_name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "NLRC k96 sum statistics are wrong: " + nlrc_k96_double_timed.second);
        }
        for (const std::string name : {"L0+L1", "L2+L3", "G0+G1"})
            require(nlrc_k96_double_timed.second.find("Result [NLRC] " + name + ": 0.01 s")
                        != std::string::npos,
                    "NLRC k96 shared task must keep end-to-end time: " +
                        nlrc_k96_double_timed.second);

        fixture->reset(5);
        auto nlrc_k96_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(nlrc_k96_triple_timed.first == 0 && fixture->multi_calls == 15,
                nlrc_k96_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>> nlrc_k96_triple_cases = {
            {"L0+L1+L2", {"L0+L1", "L2"}},
            {"L2+L3+L4", {"L2+L3", "L4"}},
            {"L0+L2+L4", {"L0", "L2", "L4"}},
            {"L2+L4+L6", {"L2", "L4", "L6"}},
        };
        for (const auto &[case_name, tasks] : nlrc_k96_triple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(nlrc_k96_triple_timed.second.find("Task result [NLRC] " + case_name +
                            "/" + tasks[i] + ": " + task_time + " s") != std::string::npos,
                        "missing NLRC k96 triple task timing: " + nlrc_k96_triple_timed.second);
            }
            const std::string sum = tasks.size() == 2 ? "0.035" : "0.058";
            require(nlrc_k96_triple_timed.second.find("Result [NLRC] " + case_name + ": " +
                        sum + " s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC k96 triple must report sum and wall time: " +
                        nlrc_k96_triple_timed.second);
        }
        require(nlrc_k96_triple_timed.second.find("Result [NLRC] G0+G1+G2: 0.01 s")
                    != std::string::npos,
                "NLRC k96 global triple must keep end-to-end time: " +
                    nlrc_k96_triple_timed.second);

        fixture->reset(5);
        auto nlrc_k96_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(nlrc_k96_quadruple_timed.first == 0 && fixture->multi_calls == 15,
                nlrc_k96_quadruple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            nlrc_k96_quadruple_cases = {
                {"L0+L1+L2+L3", {"L0+L1", "L2+L3"}},
                {"L2+L3+L4+L5", {"L2+L3", "L4+L5"}},
                {"L0+L2+L4+L5", {"L0", "L2", "L4+L5"}},
                {"L2+L3+L4+L6", {"L2+L3", "L4", "L6"}},
            };
        for (const auto &[case_name, tasks] : nlrc_k96_quadruple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(nlrc_k96_quadruple_timed.second.find("Task result [NLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing NLRC k96 quadruple task timing: " +
                            nlrc_k96_quadruple_timed.second);
            }
            const std::string sum = tasks.size() == 2 ? "0.035" : "0.058";
            require(nlrc_k96_quadruple_timed.second.find("Result [NLRC] " + case_name +
                        ": " + sum + " s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC k96 quadruple must report sum and wall time: " +
                        nlrc_k96_quadruple_timed.second);
        }
        require(nlrc_k96_quadruple_timed.second.find(
                    "Result [NLRC] G0+G1+G2+L6: 0.01 s") != std::string::npos,
                "NLRC k96 global quadruple must keep end-to-end time: " +
                    nlrc_k96_quadruple_timed.second);

        write_config("NLRC", 9, 128);
        fixture->reset(4);
        auto nlrc_k128_double_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(nlrc_k128_double_timed.first == 0 && fixture->multi_calls == 12,
                nlrc_k128_double_timed.second);
        for (const auto &[case_name, tasks] :
             std::vector<std::pair<std::string, std::pair<std::string, std::string>>>{
                 {"L0+L2", {"L0", "L2"}}, {"L0+L8", {"L0", "L8"}}}) {
            require(nlrc_k128_double_timed.second.find("Task result [NLRC] " + case_name +
                        "/" + tasks.first + ": 0.012 s") != std::string::npos,
                    "missing NLRC k128 first task timing: " + nlrc_k128_double_timed.second);
            require(nlrc_k128_double_timed.second.find("Task result [NLRC] " + case_name +
                        "/" + tasks.second + ": 0.023 s") != std::string::npos,
                    "missing NLRC k128 second task timing: " + nlrc_k128_double_timed.second);
            require(nlrc_k128_double_timed.second.find("Result [NLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC k128 double must report sum and wall time: " +
                        nlrc_k128_double_timed.second);
        }
        for (const std::string case_name : {"L0+L1", "G0+G1"})
            require(nlrc_k128_double_timed.second.find("Result [NLRC] " + case_name +
                        ": 0.01 s") != std::string::npos,
                    "NLRC k128 shared double must keep end-to-end time: " +
                        nlrc_k128_double_timed.second);

        fixture->reset(5);
        auto nlrc_k128_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(nlrc_k128_triple_timed.first == 0 && fixture->multi_calls == 15,
                nlrc_k128_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            nlrc_k128_triple_cases = {
                {"L0+L1+L2", {"L0+L1", "L2"}},
                {"L0+L1+L8", {"L0+L1", "L8"}},
                {"L0+L2+L4", {"L0", "L2", "L4"}},
                {"L0+L2+L8", {"L0", "L2", "L8"}},
            };
        for (const auto &[case_name, tasks] : nlrc_k128_triple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(nlrc_k128_triple_timed.second.find("Task result [NLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing NLRC k128 triple task timing: " +
                            nlrc_k128_triple_timed.second);
            }
            const std::string sum = tasks.size() == 2 ? "0.035" : "0.058";
            require(nlrc_k128_triple_timed.second.find("Result [NLRC] " + case_name +
                        ": " + sum + " s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC k128 triple must report sum and wall time: " +
                        nlrc_k128_triple_timed.second);
        }
        require(nlrc_k128_triple_timed.second.find(
                    "Result [NLRC] G0+G1+G2: 0.01 s") != std::string::npos,
                "NLRC k128 global triple must keep end-to-end time: " +
                    nlrc_k128_triple_timed.second);

        fixture->reset(6);
        auto nlrc_k128_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(nlrc_k128_quadruple_timed.first == 0 && fixture->multi_calls == 18,
                nlrc_k128_quadruple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            nlrc_k128_quadruple_cases = {
                {"L0+L1+L2+L3", {"L0+L1", "L2+L3"}},
                {"L0+L1+L2+L4", {"L0+L1", "L2", "L4"}},
                {"L0+L1+L2+L8", {"L0+L1", "L2", "L8"}},
                {"L0+L2+L4+L6", {"L0", "L2", "L4", "L6"}},
                {"L0+L2+L4+L8", {"L0", "L2", "L4", "L8"}},
            };
        for (const auto &[case_name, tasks] : nlrc_k128_quadruple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(nlrc_k128_quadruple_timed.second.find("Task result [NLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing NLRC k128 quadruple task timing: " +
                            nlrc_k128_quadruple_timed.second);
            }
            const std::string sum = tasks.size() == 2 ? "0.035" :
                                    tasks.size() == 3 ? "0.058" : "0.081";
            require(nlrc_k128_quadruple_timed.second.find("Result [NLRC] " + case_name +
                        ": " + sum + " s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC k128 quadruple must report sum and wall time: " +
                        nlrc_k128_quadruple_timed.second);
        }
        require(nlrc_k128_quadruple_timed.second.find(
                    "Result [NLRC] G0+G1+G2+L8: 0.01 s") != std::string::npos,
                "NLRC k128 global quadruple must keep end-to-end time: " +
                    nlrc_k128_quadruple_timed.second);

        write_config("OptimalLRC", 3);
        fixture->reset(3);
        auto timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(timed.first == 0 && fixture->multi_calls == 9, timed.second);
        for (const std::string name : {"L0+L1/L0", "L0+L2/L0"})
            require(timed.second.find("Task result [OptimalLRC] " + name + ": 0.012 s") != std::string::npos,
                    "missing first task timing: " + timed.second);
        for (const std::string name : {"L0+L1/L1", "L0+L2/L2"})
            require(timed.second.find("Task result [OptimalLRC] " + name + ": 0.023 s") != std::string::npos,
                    "missing second task timing: " + timed.second);
        for (const std::string name : {"L0+L1", "L0+L2"}) {
            require(timed.second.find("Result [OptimalLRC] " + name + ": 0.035 s (sum; wall=0.01 s)")
                        != std::string::npos, "case must report sum and wall time: " + timed.second);
            require(timed.second.find("Summary [OptimalLRC] " + name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos, "sum statistics include warmup or wall time: " + timed.second);
        }
        require(timed.second.find("Result [OptimalLRC] G0+G1: 0.01 s") != std::string::npos,
                "shared global task must keep end-to-end time: " + timed.second);
        fixture->omit_task_times = true;
        fixture->reset();
        auto stale = run(argv[1], directory, {"double", "--stripe-id", "8"});
        require(stale.first != 0 && stale.second.find("Missing or invalid per-task") != std::string::npos,
                "missing task timings silently produced a zero sum: " + stale.second);
        fixture->omit_task_times = false;
        write_config("UniformLRC", 4, 96);
        fixture->reset(3);
        auto uniform_k96_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(uniform_k96_timed.first == 0 && fixture->multi_calls == 9,
                uniform_k96_timed.second);
        const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>
            uniform_k96_cases = {
                {"L0+L1", {"L0", "L1"}}, {"L1+L2", {"L1", "L2"}},
            };
        for (const auto &[case_name, tasks] : uniform_k96_cases) {
            require(uniform_k96_timed.second.find("Task result [UniformLRC] " + case_name +
                        "/" + tasks.first + ": 0.012 s") != std::string::npos,
                    "missing UniformLRC k96 first task timing: " + uniform_k96_timed.second);
            require(uniform_k96_timed.second.find("Task result [UniformLRC] " + case_name +
                        "/" + tasks.second + ": 0.023 s") != std::string::npos,
                    "missing UniformLRC k96 second task timing: " + uniform_k96_timed.second);
            require(uniform_k96_timed.second.find("Result [UniformLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "UniformLRC k96 case must report sum and wall time: " +
                        uniform_k96_timed.second);
            require(uniform_k96_timed.second.find("Summary [UniformLRC] " + case_name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "UniformLRC k96 sum statistics are wrong: " + uniform_k96_timed.second);
        }
        require(uniform_k96_timed.second.find("Result [UniformLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "UniformLRC k96 G0+G1 must keep end-to-end time: " +
                    uniform_k96_timed.second);

        fixture->reset(3);
        auto uniform_k96_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 96);
        require(uniform_k96_triple_timed.first == 0 && fixture->multi_calls == 9,
                uniform_k96_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            uniform_k96_triple_cases = {
                {"L0+L1+L2", {"L0", "L1", "L2"}},
                {"L1+L2+L3", {"L1", "L2", "L3"}},
            };
        for (const auto &[case_name, tasks] : uniform_k96_triple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(uniform_k96_triple_timed.second.find("Task result [UniformLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing UniformLRC k96 triple task timing: " +
                            uniform_k96_triple_timed.second);
            }
            require(uniform_k96_triple_timed.second.find("Result [UniformLRC] " + case_name +
                        ": 0.058 s (sum; wall=0.01 s)") != std::string::npos,
                    "UniformLRC k96 triple must report sum and wall time: " +
                        uniform_k96_triple_timed.second);
            require(uniform_k96_triple_timed.second.find("Summary [UniformLRC] " + case_name +
                        ": success=2/2 min=0.058 median=0.058 p95=0.058 max=0.058 s")
                        != std::string::npos,
                    "UniformLRC k96 triple sum statistics are wrong: " +
                        uniform_k96_triple_timed.second);
        }
        require(uniform_k96_triple_timed.second.find(
                    "Result [UniformLRC] G0+G1+G2: 0.01 s") != std::string::npos,
                "UniformLRC k96 global triple must keep end-to-end time: " +
                    uniform_k96_triple_timed.second);

        write_config("UniformLRC", 5, 128);
        fixture->reset(3);
        auto uniform_k128_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(uniform_k128_timed.first == 0 && fixture->multi_calls == 9,
                uniform_k128_timed.second);
        const std::vector<std::pair<std::string, std::pair<std::string, std::string>>>
            uniform_k128_cases = {
                {"L0+L1", {"L0", "L1"}}, {"L0+L4", {"L0", "L4"}},
            };
        for (const auto &[case_name, tasks] : uniform_k128_cases) {
            require(uniform_k128_timed.second.find("Task result [UniformLRC] " + case_name +
                        "/" + tasks.first + ": 0.012 s") != std::string::npos,
                    "missing UniformLRC k128 first task timing: " + uniform_k128_timed.second);
            require(uniform_k128_timed.second.find("Task result [UniformLRC] " + case_name +
                        "/" + tasks.second + ": 0.023 s") != std::string::npos,
                    "missing UniformLRC k128 second task timing: " + uniform_k128_timed.second);
            require(uniform_k128_timed.second.find("Result [UniformLRC] " + case_name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "UniformLRC k128 case must report sum and wall time: " +
                        uniform_k128_timed.second);
            require(uniform_k128_timed.second.find("Summary [UniformLRC] " + case_name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "UniformLRC k128 sum statistics are wrong: " + uniform_k128_timed.second);
        }
        require(uniform_k128_timed.second.find("Result [UniformLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "UniformLRC k128 G0+G1 must keep end-to-end time: " +
                    uniform_k128_timed.second);

        fixture->reset(3);
        auto uniform_k128_triple_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(uniform_k128_triple_timed.first == 0 && fixture->multi_calls == 9,
                uniform_k128_triple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            uniform_k128_triple_cases = {
                {"L0+L1+L2", {"L0", "L1", "L2"}},
                {"L0+L1+L4", {"L0", "L1", "L4"}},
            };
        for (const auto &[case_name, tasks] : uniform_k128_triple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(uniform_k128_triple_timed.second.find("Task result [UniformLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing UniformLRC k128 triple task timing: " +
                            uniform_k128_triple_timed.second);
            }
            require(uniform_k128_triple_timed.second.find("Result [UniformLRC] " + case_name +
                        ": 0.058 s (sum; wall=0.01 s)") != std::string::npos,
                    "UniformLRC k128 triple must report sum and wall time: " +
                        uniform_k128_triple_timed.second);
            require(uniform_k128_triple_timed.second.find("Summary [UniformLRC] " + case_name +
                        ": success=2/2 min=0.058 median=0.058 p95=0.058 max=0.058 s")
                        != std::string::npos,
                    "UniformLRC k128 triple sum statistics are wrong: " +
                        uniform_k128_triple_timed.second);
        }
        require(uniform_k128_triple_timed.second.find(
                    "Result [UniformLRC] G0+G1+G2: 0.01 s") != std::string::npos,
                "UniformLRC k128 global triple must keep end-to-end time: " +
                    uniform_k128_triple_timed.second);

        fixture->reset(3);
        auto uniform_k128_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"}, 128);
        require(uniform_k128_quadruple_timed.first == 0 && fixture->multi_calls == 9,
                uniform_k128_quadruple_timed.second);
        const std::vector<std::pair<std::string, std::vector<std::string>>>
            uniform_k128_quadruple_cases = {
                {"L0+L1+L2+L3", {"L0", "L1", "L2", "L3"}},
                {"L0+L1+L2+L4", {"L0", "L1", "L2", "L4"}},
            };
        for (const auto &[case_name, tasks] : uniform_k128_quadruple_cases) {
            for (size_t i = 0; i < tasks.size(); ++i) {
                const std::string task_time = i == 0 ? "0.012" : "0.023";
                require(uniform_k128_quadruple_timed.second.find("Task result [UniformLRC] " +
                            case_name + "/" + tasks[i] + ": " + task_time + " s")
                            != std::string::npos,
                        "missing UniformLRC k128 quadruple task timing: " +
                            uniform_k128_quadruple_timed.second);
            }
            require(uniform_k128_quadruple_timed.second.find("Result [UniformLRC] " + case_name +
                        ": 0.081 s (sum; wall=0.01 s)") != std::string::npos,
                    "UniformLRC k128 quadruple must report sum and wall time: " +
                        uniform_k128_quadruple_timed.second);
            require(uniform_k128_quadruple_timed.second.find("Summary [UniformLRC] " + case_name +
                        ": success=2/2 min=0.081 median=0.081 p95=0.081 max=0.081 s")
                        != std::string::npos,
                    "UniformLRC k128 quadruple sum statistics are wrong: " +
                        uniform_k128_quadruple_timed.second);
        }
        require(uniform_k128_quadruple_timed.second.find(
                    "Result [UniformLRC] G0+G1+G2+L4: 0.01 s") != std::string::npos,
                "UniformLRC k128 global quadruple must keep end-to-end time: " +
                    uniform_k128_quadruple_timed.second);

        write_config("UniformLRC", 3);
        fixture->reset(3);
        auto uniform_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(uniform_timed.first == 0 && fixture->multi_calls == 9, uniform_timed.second);
        for (const std::string name : {"L0+L1/L0", "L0+L2/L0"})
            require(uniform_timed.second.find("Task result [UniformLRC] " + name + ": 0.012 s")
                        != std::string::npos,
                    "missing UniformLRC first task timing: " + uniform_timed.second);
        for (const std::string name : {"L0+L1/L1", "L0+L2/L2"})
            require(uniform_timed.second.find("Task result [UniformLRC] " + name + ": 0.023 s")
                        != std::string::npos,
                    "missing UniformLRC second task timing: " + uniform_timed.second);
        for (const std::string name : {"L0+L1", "L0+L2"}) {
            require(uniform_timed.second.find("Result [UniformLRC] " + name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "UniformLRC case must report sum and wall time: " + uniform_timed.second);
            require(uniform_timed.second.find("Summary [UniformLRC] " + name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "UniformLRC sum statistics are wrong: " + uniform_timed.second);
        }
        require(uniform_timed.second.find("Result [UniformLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "UniformLRC shared global task must keep end-to-end time: " + uniform_timed.second);
        write_config("NLRC", 5);
        fixture->reset(3);
        auto nlrc_double_timed = run(argv[1], directory,
            {"double", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(nlrc_double_timed.first == 0 && fixture->multi_calls == 12,
                nlrc_double_timed.second);
        for (const std::string name : {"L0+L2/L0", "L0+L4/L0"})
            require(nlrc_double_timed.second.find("Task result [NLRC] " + name + ": 0.012 s")
                        != std::string::npos,
                    "missing NLRC double first task timing: " + nlrc_double_timed.second);
        for (const std::string name : {"L0+L2/L2", "L0+L4/L4"})
            require(nlrc_double_timed.second.find("Task result [NLRC] " + name + ": 0.023 s")
                        != std::string::npos,
                    "missing NLRC double second task timing: " + nlrc_double_timed.second);
        for (const std::string name : {"L0+L2", "L0+L4"}) {
            require(nlrc_double_timed.second.find("Result [NLRC] " + name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC double case must report sum and wall time: " + nlrc_double_timed.second);
            require(nlrc_double_timed.second.find("Summary [NLRC] " + name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "NLRC double sum statistics are wrong: " + nlrc_double_timed.second);
        }
        require(nlrc_double_timed.second.find("Result [NLRC] L0+L1: 0.01 s")
                    != std::string::npos,
                "NLRC L0+L1 shared task must keep end-to-end time: " + nlrc_double_timed.second);
        require(nlrc_double_timed.second.find("Result [NLRC] G0+G1: 0.01 s")
                    != std::string::npos,
                "NLRC G0+G1 shared task must keep end-to-end time: " + nlrc_double_timed.second);

        fixture->reset(2);
        auto nlrc_quadruple_timed = run(argv[1], directory,
            {"quadruple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(nlrc_quadruple_timed.first == 0 && fixture->multi_calls == 6,
                nlrc_quadruple_timed.second);
        require(nlrc_quadruple_timed.second.find(
                    "Task result [NLRC] L0+L1+L2+L3/L0+L1: 0.012 s") != std::string::npos,
                "missing NLRC L0+L1 shared-task timing: " + nlrc_quadruple_timed.second);
        require(nlrc_quadruple_timed.second.find(
                    "Task result [NLRC] L0+L1+L2+L3/L2+L3: 0.023 s") != std::string::npos,
                "missing NLRC L2+L3 shared-task timing: " + nlrc_quadruple_timed.second);
        require(nlrc_quadruple_timed.second.find(
                    "Result [NLRC] L0+L1+L2+L3: 0.035 s (sum; wall=0.01 s)")
                    != std::string::npos,
                "NLRC local quadruple must report sum and wall time: " +
                    nlrc_quadruple_timed.second);
        require(nlrc_quadruple_timed.second.find(
                    "Summary [NLRC] L0+L1+L2+L3: success=2/2 min=0.035 median=0.035 "
                    "p95=0.035 max=0.035 s") != std::string::npos,
                "NLRC local quadruple sum statistics are wrong: " +
                    nlrc_quadruple_timed.second);
        require(nlrc_quadruple_timed.second.find(
                    "Result [NLRC] G0+G1+G2+L0: 0.01 s") != std::string::npos,
                "NLRC global quadruple must keep end-to-end time: " +
                    nlrc_quadruple_timed.second);

        fixture->reset(3);
        auto nlrc_timed = run(argv[1], directory,
            {"triple", "--stripe-id", "8", "--repeat", "2", "--warmup", "1"});
        require(nlrc_timed.first == 0 && fixture->multi_calls == 9, nlrc_timed.second);
        for (const std::string name : {"L0+L1+L2/L0+L1", "L0+L1+L4/L0+L1"})
            require(nlrc_timed.second.find("Task result [NLRC] " + name + ": 0.012 s")
                        != std::string::npos,
                    "missing NLRC shared local task timing: " + nlrc_timed.second);
        for (const std::string name : {"L0+L1+L2/L2", "L0+L1+L4/L4"})
            require(nlrc_timed.second.find("Task result [NLRC] " + name + ": 0.023 s")
                        != std::string::npos,
                    "missing NLRC second local task timing: " + nlrc_timed.second);
        for (const std::string name : {"L0+L1+L2", "L0+L1+L4"}) {
            require(nlrc_timed.second.find("Result [NLRC] " + name +
                        ": 0.035 s (sum; wall=0.01 s)") != std::string::npos,
                    "NLRC case must report sum and wall time: " + nlrc_timed.second);
            require(nlrc_timed.second.find("Summary [NLRC] " + name +
                        ": success=2/2 min=0.035 median=0.035 p95=0.035 max=0.035 s")
                        != std::string::npos,
                    "NLRC sum statistics are wrong: " + nlrc_timed.second);
        }
        require(nlrc_timed.second.find("Result [NLRC] G0+G1+G2: 0.01 s")
                    != std::string::npos,
                "NLRC shared global task must keep end-to-end time: " + nlrc_timed.second);

        write_config("NLRC", 9, 128);
        fixture->reset(2);
        auto muti = run(argv[1], directory,
            {"muti", "--stripe-id", "8"}, 128);
        require(muti.first == 0 && fixture->multi_calls == 2, muti.second);
        require(muti.second.find("Case G0+G1") != std::string::npos &&
                muti.second.find("Case G0+G1+G2") != std::string::npos,
                "muti scenarios missing: " + muti.second);
        for (const std::string label : {"source read: 0.101 s",
                 "coefficient solve: 0.202 s", "AVX2 encode: 0.303 s",
                 "per-output write-back G0: 0.404 s",
                 "per-output write-back G1: 0.505 s",
                 "per-output write-back G2: 0.606 s"})
            require(muti.second.find(label) != std::string::npos,
                    "missing muti breakdown label " + label + ": " + muti.second);
        std::cout << "PASS: muti mock breakdown reaches benchmark output" << std::endl;

        std::cout << "PASS: HLRC k64/k96/k128 double/triple/quadruple, AzureLRC k64/k96/k128 multi-block timings, OptimalLRC k64/k96/k128 double/triple/quadruple timings, and UniformLRC k64/k96/k128 double/triple/quadruple timings, sums"
                  << ", shared global timing; NLRC k64/k96/k128 multi-block task-time sums"
                  << "; stale replies" << std::endl;
        write_config("OLRC", 7, 96);
        fixture->reset(1);
        auto olrc_new = run(argv[1], directory, {"single", "--warmup", "1", "--repeat", "2"}, 96);
        require(olrc_new.first == 0 && fixture->set_calls == 2 && fixture->single_calls == 3,
                olrc_new.second);
        const auto encoding_pos = olrc_new.second.find("Encoding result:");
        require(encoding_pos != std::string::npos &&
                olrc_new.second.find("Encoding result:", encoding_pos + 1) == std::string::npos,
                "expected exactly one encoding record: " + olrc_new.second);
        double seconds = 0.0, mib_per_second = 0.0;
        require(std::sscanf(olrc_new.second.c_str() + encoding_pos,
                            "Encoding result: code=OLRC, k=96, r=3, z=7, block_size_bytes=4096, "
                            "stripe=9, encode_time_s=%lf, encode_throughput_MiBps=%lf",
                            &seconds, &mib_per_second) == 2 &&
                seconds > 0.0 && mib_per_second > 0.0 &&
                std::abs(seconds * mib_per_second - 0.375) < 1e-5,
                "invalid encoding timing or throughput: " + olrc_new.second);
        for (const int round : {1, 2})
            require(olrc_new.second.find("Single-block decode timing [OLRC] L0, round=" +
                        std::to_string(round) +
                        ", source_blocks=27, block_size_bytes=4096, repair_time_s=0.01: status=ok, "
                        "coefficient_solve_s=0.002, table_init_and_reconstruct_s=0.003, "
                        "decode_time_s=0.005, decode_throughput_MiBps=0.78125\n") !=
                        std::string::npos, "incorrect single-block timing or throughput: " + olrc_new.second);
        fixture->reset();
        fixture->omit_single_timing = true;
        auto olrc_reused = run(argv[1], directory, {"single", "--stripe-id", "9"}, 96);
        require(olrc_reused.first == 0 && fixture->set_calls == 2 && fixture->single_calls == 1 &&
                olrc_reused.second.find("Encoding result:") == std::string::npos,
                "existing stripe must not report an encoding sample: " + olrc_reused.second);
        require(olrc_reused.second.find("Single-block decode timing [OLRC] L0, round=1, source_blocks=27, "
                                        "block_size_bytes=4096, repair_time_s=0.01: status=timing_unavailable")
                    != std::string::npos &&
                olrc_reused.second.find("decode_throughput_MiBps=") == std::string::npos,
                "missing timing must be reported without throughput: " + olrc_reused.second);
        std::cout << "PASS: OLRC k96 reports encoding only for a new stripe" << std::endl;

        server->Shutdown();
        std::filesystem::remove_all(directory);
        std::_Exit(0);
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << "; fixture: " << directory << std::endl;
        std::_Exit(1);
    }
}
