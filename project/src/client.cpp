#include "client.h"
#include "coordinator.grpc.pb.h"

#include "encoder.h"
#include "repair_transport_strategy.h"
#include "rp_transport.h"
#include <algorithm>
#include <asio.hpp>
#include <assert.h>
#include <chrono>
#include <thread>
namespace ECProject {
namespace {
coordinator_proto::RepairTransport proto_repair_transport(
    const std::string &value) {
  if (value.empty())
    return coordinator_proto::REPAIR_TRANSPORT_UNSPECIFIED;
  switch (parse_repair_transport(value, "client transport argument")) {
  case RepairTransport::Centralized:
    return coordinator_proto::REPAIR_TRANSPORT_CENTRALIZED;
  case RepairTransport::Ppr:
    return coordinator_proto::REPAIR_TRANSPORT_PPR;
  case RepairTransport::Rp:
    return coordinator_proto::REPAIR_TRANSPORT_RP;
  }
  throw std::invalid_argument("Unknown repair transport");
}
} // namespace
std::string Client::sayHelloToCoordinatorByGrpc(std::string hello) {
  coordinator_proto::RequestToCoordinator request;
  request.set_name(hello);
  coordinator_proto::ReplyFromCoordinator reply;
  grpc::ClientContext context;
  grpc::Status status =
      m_coordinator_ptr->sayHelloToCoordinator(&context, request, &reply);
  if (status.ok()) {
    return reply.message();
  } else {
    std::cout << status.error_code() << ": " << status.error_message()
              << std::endl;
    return "RPC failed";
  }
}
/*
  Function: set
  1. send the set request including the information of key and valuesize to the
  coordinator
  2. get the address of proxy
  3. send the value to the proxy by socket
*/
bool Client::set(std::string key, std::string value) {
  grpc::ClientContext get_proxy_ip_port;
  coordinator_proto::RequestProxyIPPort request;
  coordinator_proto::ReplyProxyIPPort reply;
  request.set_key(key);
  request.set_valuesizebytes(value.size());
  grpc::Status status = m_coordinator_ptr->uploadOriginKeyValue(
      &get_proxy_ip_port, request, &reply);
  if (!status.ok()) {
    std::cout << "[SET] upload data failed!" << std::endl;
    return false;
  } else {
    std::string proxy_ip = reply.proxyip();
    int proxy_port = reply.proxyport();
    std::cout << "[SET] Send " << key << " to proxy_address:" << proxy_ip << ":"
              << proxy_port << std::endl;
    // read to send the value
    asio::io_context io_context;
    asio::error_code error;
    asio::ip::tcp::resolver resolver(io_context);
    asio::ip::tcp::resolver::results_type endpoints =
        resolver.resolve(proxy_ip, std::to_string(proxy_port));
    asio::ip::tcp::socket sock_data(io_context);
    asio::connect(sock_data, endpoints);

    // std::cout << "[SET] key_size:" << key.size() << ", value_size:" <<
    // value.size(); std::cout << ", proxy_address:" << proxy_ip << ":" <<
    // proxy_port << std::endl;
    asio::write(sock_data, asio::buffer(key, key.size()), error);
    asio::write(sock_data, asio::buffer(value, value.size()), error);
    asio::error_code ignore_ec;
    sock_data.shutdown(asio::ip::tcp::socket::shutdown_send, ignore_ec);
    sock_data.close(ignore_ec);

    // check if metadata is saved successfully
    grpc::ClientContext check_commit;
    coordinator_proto::AskIfSuccess request;
    request.set_key(key);
    OpperateType opp = SET;
    request.set_opp(opp);
    coordinator_proto::RepIfSuccess reply;
    grpc::Status status;
    status =
        m_coordinator_ptr->checkCommitAbort(&check_commit, request, &reply);
    if (status.ok()) {
      if (reply.ifcommit()) {
        return true;
      } else {
        std::cout << "[SET] " << key << " not commit!!!!!" << std::endl;
      }
    } else {
      std::cout << "[SET] " << key << " Fail to check!!!!!" << std::endl;
    }
  }
  return false;
}

int Client::get_append_slice_plans(
    std::string append_mode, const int curr_logical_offset,
    const int append_size,
    std::vector<std::vector<int>> *node_slice_sizes_per_node,
    std::vector<int> *modified_data_block_nums_per_node,
    std::vector<int> *data_ptr_size_array, int &parity_slice_size,
    int &parity_slice_offset) {
  assert(node_slice_sizes_per_node->size() == m_sys_config->z);
  assert(modified_data_block_nums_per_node->size() == m_sys_config->z);
  assert(append_mode == "UNILRC_MODE" || append_mode == "CACHED_MODE");

  int unit_size = m_sys_config->UnitSize;
  int num_unit_stripes =
      (curr_logical_offset + append_size - 1) / (unit_size * m_sys_config->k) -
      curr_logical_offset / (unit_size * m_sys_config->k) + 1;
  int curr_block_id = (curr_logical_offset / unit_size) % m_sys_config->k;
  int num_units = (curr_logical_offset + append_size - 1) / unit_size -
                  curr_logical_offset / unit_size + 1;
  int start_data_block_id = curr_block_id;

  parity_slice_size = num_unit_stripes * unit_size;
  parity_slice_offset =
      curr_logical_offset / (unit_size * m_sys_config->k) * unit_size;
  if (append_mode == "UNILRC_MODE") {
    if (num_units == 1) {
      parity_slice_size = append_size;
      parity_slice_offset += curr_logical_offset % unit_size;
    }
    if (num_unit_stripes > 1 && (curr_logical_offset + append_size - 1) %
                                        (unit_size * m_sys_config->k) <
                                    unit_size - 1) {
      parity_slice_size = (num_unit_stripes - 1) * unit_size +
                          (curr_logical_offset + append_size - 1) %
                              (unit_size * m_sys_config->k) +
                          1;
    }
  }

  std::map<int, int> block_to_slice_sizes;
  int tmp_size = append_size;
  int tmp_offset = curr_logical_offset;

  while (tmp_size > 0) {
    int sub_slice_size = unit_size;
    // first slice
    if (tmp_size == append_size && curr_logical_offset % unit_size != 0) {
      sub_slice_size =
          std::min(unit_size - curr_logical_offset % unit_size, append_size);
    } else {
      sub_slice_size = std::min(unit_size, tmp_size);
    }
    if (block_to_slice_sizes.find(curr_block_id) ==
        block_to_slice_sizes.end()) {
      block_to_slice_sizes[curr_block_id] = sub_slice_size;
    } else {
      block_to_slice_sizes[curr_block_id] += sub_slice_size;
    }
    curr_block_id = (curr_block_id + 1) % m_sys_config->k;
    tmp_size -= sub_slice_size;
    tmp_offset += sub_slice_size;
  }

  for (int i = m_sys_config->k; i < m_sys_config->n; i++) {
    block_to_slice_sizes[i] = parity_slice_size;
  }

  for (int i = 0; i < m_sys_config->z; i++) {
    for (int j = i * m_sys_config->k / m_sys_config->z;
         j < (i + 1) * m_sys_config->k / m_sys_config->z; j++) {
      if (block_to_slice_sizes.find(j) != block_to_slice_sizes.end()) {
        node_slice_sizes_per_node->at(i).push_back(block_to_slice_sizes[j]);
        modified_data_block_nums_per_node->at(i)++;
        data_ptr_size_array->push_back(block_to_slice_sizes[j]);
      }
    }

    for (int j = m_sys_config->k + i * m_sys_config->r / m_sys_config->z;
         j < m_sys_config->k + (i + 1) * m_sys_config->r / m_sys_config->z;
         j++) {
      node_slice_sizes_per_node->at(i).push_back(block_to_slice_sizes[j]);
    }

    for (int j = m_sys_config->k + m_sys_config->r +
                 i * m_sys_config->z / m_sys_config->z;
         j < m_sys_config->k + m_sys_config->r +
                 (i + 1) * m_sys_config->z / m_sys_config->z;
         j++) {
      node_slice_sizes_per_node->at(i).push_back(block_to_slice_sizes[j]);
    }
  }

  return start_data_block_id;
}

void Client::split_for_append_data_and_parity(
    const coordinator_proto::ReplyProxyIPsPorts *reply_proxy_ips_ports,
    const std::vector<char *> &node_slice_data,
    const std::vector<std::vector<int>> &node_slice_sizes_per_node,
    const std::vector<int> &modified_data_block_nums_per_node,
    std::vector<char *> &data_ptr_array,
    std::vector<char *> &global_parity_ptr_array,
    std::vector<char *> &local_parity_ptr_array) {
  for (int i = 0; i < node_slice_data.size(); i++) {
    std::vector<size_t> node_slice_sizes(node_slice_sizes_per_node[i].begin(),
                                         node_slice_sizes_per_node[i].end());
    std::vector<char *> node_slices = m_toolbox->splitCharPointer(
        node_slice_data[i],
        static_cast<size_t>(reply_proxy_ips_ports->node_slice_sizes(i)),
        node_slice_sizes);
    if (modified_data_block_nums_per_node[i] > 0) {
      data_ptr_array.insert(data_ptr_array.end(), node_slices.begin(),
                            node_slices.begin() +
                                modified_data_block_nums_per_node[i]);
    }
    global_parity_ptr_array.insert(
        global_parity_ptr_array.end(),
        node_slices.begin() + modified_data_block_nums_per_node[i],
        node_slices.begin() + modified_data_block_nums_per_node[i] +
            (m_sys_config->r / m_sys_config->z));
    local_parity_ptr_array.insert(local_parity_ptr_array.end(),
                                  node_slices.begin() +
                                      modified_data_block_nums_per_node[i] +
                                      (m_sys_config->r / m_sys_config->z),
                                  node_slices.end());
  }
}

/*
bool Client::append(int append_size)
{
  int tmp_append_size = append_size;
  // align to aligned size
  tmp_append_size = (tmp_append_size + m_sys_config->AlignedSize - 1) /
m_sys_config->AlignedSize * m_sys_config->AlignedSize;

  while (tmp_append_size > 0)
  {
    int sub_append_size = std::min(static_cast<unsigned int>(tmp_append_size),
m_sys_config->BlockSize * m_sys_config->k - m_append_logical_offset);

    bool if_append_success = false;
    if (m_sys_config->AppendMode == "UNILRC_MODE" || m_sys_config->AppendMode ==
"CACHED_MODE")
    {
      if_append_success = sub_append(sub_append_size);
    }
    else if (m_sys_config->AppendMode == "REP_MODE")
    {
      if_append_success = sub_append_in_rep_mode(sub_append_size);
    }

    if (!if_append_success)
    {
      std::cout << "[APPEND148] Sub append failed with sub append size " <<
sub_append_size << " with mode " << m_sys_config->AppendMode << "!" <<
std::endl; return false;
    }
    tmp_append_size -= sub_append_size;
  }

  return true;
}
*/

/*bool Client::sub_append_in_rep_mode(int append_size)
{
  grpc::ClientContext get_proxy_ip_port;
  coordinator_proto::RequestProxyIPPort request;
  coordinator_proto::ReplyProxyIPsPorts reply;
  request.set_key(m_clientID);
  request.set_valuesizebytes(append_size);
  request.set_append_mode(m_sys_config->AppendMode);
  grpc::Status status = m_coordinator_ptr->uploadAppendValue(&get_proxy_ip_port,
request, &reply);

  if (!status.ok())
  {
    std::cout << "[APPEND216] upload data failed!" << std::endl;
    return false;
  }
  else
  {
    std::vector<std::thread> threads;
    std::vector<char *> node_slice_data =
m_toolbox->splitCharPointer(m_pre_allocated_buffer, &reply);
    std::unique_ptr<bool[]> if_commit_arr(new bool[reply.append_keys_size()]);
    std::fill_n(if_commit_arr.get(), reply.append_keys_size(), false);

    for (int i = 0; i < reply.append_keys_size(); i++)
    {
      threads.push_back(std::thread(&Client::async_append_to_proxies,
                                    this, node_slice_data[i],
reply.append_keys(i), reply.node_slice_sizes(i), reply.proxyips(i),
reply.proxyports(i), i, if_commit_arr.get()));
    }
    for (auto &thread : threads)
    {
      thread.join();
    }

    // check if all appends are successful
    bool all_true = std::all_of(if_commit_arr.get(), if_commit_arr.get() +
reply.append_keys_size(), [](bool val) { return val == true; });

    if (all_true)
    {
      // std::cout << "[APPEND244] Client " << m_clientID << " append " <<
append_size << " bytes successfully!" << std::endl; m_append_logical_offset =
(m_append_logical_offset + append_size) % (m_sys_config->BlockSize *
m_sys_config->k); return true;
    }
    else
    {
      return false;
    }
  }

  return true;
}*/

void Client::async_append_to_proxies(char *node_slice_data,
                                     std::string append_key,
                                     int node_slice_size, std::string proxy_ip,
                                     int proxy_port, int index,
                                     bool *if_commit_arr) {
  // std::cout << "[Append174] Appending size " << node_slice_size << " to
  // proxy_address:" << proxy_ip << ":" << proxy_port << std::endl;
  asio::io_context io_context;
  asio::error_code error;
  asio::ip::tcp::resolver resolver(io_context);
  asio::ip::tcp::resolver::results_type endpoints =
      resolver.resolve(proxy_ip, std::to_string(proxy_port));
  asio::ip::tcp::socket sock_data(io_context);
  asio::connect(sock_data, endpoints);

  asio::write(sock_data, asio::buffer(node_slice_data, node_slice_size), error);
  asio::error_code ignore_ec;
  sock_data.shutdown(asio::ip::tcp::socket::shutdown_send, ignore_ec);
  sock_data.close(ignore_ec);

  // check if metadata is saved successfully
  grpc::ClientContext check_commit;
  coordinator_proto::AskIfSuccess request;
  request.set_key(append_key);
  OpperateType opp = APPEND;
  request.set_opp(opp);
  coordinator_proto::RepIfSuccess reply;
  grpc::Status status;
  status = m_coordinator_ptr->checkCommitAbort(&check_commit, request, &reply);
  if (status.ok()) {
    if (reply.ifcommit()) {
      if_commit_arr[index] = true;
    } else {
      std::cout << "[APPEND205] " << append_key << " not commit!!!!!"
                << " node_slice_size: " << node_slice_size
                << " proxy_ip: " << proxy_ip << " proxy_port: " << proxy_port
                << std::endl;
    }
  } else {
    std::cout << "[APPEND210] " << append_key << " Fail to check!!!!!"
              << " node_slice_size: " << node_slice_size
              << " proxy_ip: " << proxy_ip << " proxy_port: " << proxy_port
              << std::endl;
  }
}

void Client::get_cached_parity_slices(
    std::vector<char *> &global_parity_ptr_array,
    std::vector<char *> &local_parity_ptr_array, const int parity_slice_size,
    const int parity_slice_offset) {
  assert(global_parity_ptr_array.size() == m_sys_config->r);
  assert(local_parity_ptr_array.size() == m_sys_config->z);
  for (int i = 0; i < global_parity_ptr_array.size(); i++) {
    memcpy(global_parity_ptr_array[i], m_cached_buffer[i] + parity_slice_offset,
           parity_slice_size);
  }
  for (int i = 0; i < local_parity_ptr_array.size(); i++) {
    memcpy(local_parity_ptr_array[i],
           m_cached_buffer[i + m_sys_config->r] + parity_slice_offset,
           parity_slice_size);
  }
}

void Client::cache_latest_parity_slices(
    std::vector<char *> &global_parity_ptr_array,
    std::vector<char *> &local_parity_ptr_array, const int parity_slice_size,
    const int parity_slice_offset) {
  for (int i = 0; i < global_parity_ptr_array.size(); i++) {
    memcpy(m_cached_buffer[i] + parity_slice_offset, global_parity_ptr_array[i],
           parity_slice_size);
  }
  for (int i = 0; i < local_parity_ptr_array.size(); i++) {
    memcpy(m_cached_buffer[i + m_sys_config->r] + parity_slice_offset,
           local_parity_ptr_array[i], parity_slice_size);
  }
}

void Client::split_for_set_data_and_parity(
    const coordinator_proto::ReplyProxyIPsPorts *reply_proxy_ips_ports,
    const std::vector<char *> &node_slice_data,
    const std::vector<int> &data_block_num_per_group,
    const std::vector<int> &global_parity_block_num_per_group,
    const std::vector<int> &local_parity_block_num_per_group,
    std::vector<char *> &data_ptr_array,
    std::vector<char *> &global_parity_ptr_array,
    std::vector<char *> &local_parity_ptr_array) {
  for (int i = 0; i < node_slice_data.size(); i++) {
    std::vector<size_t> node_slice_sizes(
        data_block_num_per_group[i] + global_parity_block_num_per_group[i] +
            local_parity_block_num_per_group[i],
        m_sys_config->BlockSize);
    std::vector<char *> node_slices = m_toolbox->splitCharPointer(
        node_slice_data[i], reply_proxy_ips_ports->node_slice_sizes(i),
        node_slice_sizes);
    data_ptr_array.insert(data_ptr_array.end(), node_slices.begin(),
                          node_slices.begin() + data_block_num_per_group[i]);
    global_parity_ptr_array.insert(
        global_parity_ptr_array.end(),
        node_slices.begin() + data_block_num_per_group[i],
        node_slices.begin() + data_block_num_per_group[i] +
            global_parity_block_num_per_group[i]);
    local_parity_ptr_array.insert(
        local_parity_ptr_array.end(),
        node_slices.begin() + data_block_num_per_group[i] +
            global_parity_block_num_per_group[i],
        node_slices.begin() + data_block_num_per_group[i] +
            global_parity_block_num_per_group[i] +
            local_parity_block_num_per_group[i]);
  }
}

// add a stripe each time
bool Client::set() {
  if (m_pre_allocated_buffer == nullptr) {
    std::cerr << "[SET] Client was constructed without a set buffer"
              << std::endl;
    return false;
  }
  grpc::ClientContext get_proxy_ip_port;
  coordinator_proto::RequestProxyIPPort request;
  coordinator_proto::ReplyProxyIPsPorts reply;
  request.set_key(m_clientID);
  request.set_valuesizebytes(static_cast<size_t>(m_sys_config->BlockSize) *
                             static_cast<size_t>(m_sys_config->k));
  request.set_append_mode("UNILRC_MODE");
  grpc::Status status =
      m_coordinator_ptr->uploadSetValue(&get_proxy_ip_port, request, &reply);

  if (!status.ok()) {
    std::cout << "[SET402] upload data failed!" << std::endl;
    return false;
  } else {
    std::vector<std::thread> threads;
    assert((reply.sum_append_size() ==
            static_cast<size_t>(m_sys_config->BlockSize) *
                static_cast<size_t>(m_sys_config->k + m_sys_config->r +
                                    m_sys_config->z)) &&
           "sum_append_size is not equal to the block stripe size!");
    std::vector<char *> node_slice_data =
        m_toolbox->splitCharPointer(m_pre_allocated_buffer, &reply);
    std::unique_ptr<bool[]> if_commit_arr(new bool[reply.append_keys_size()]);
    std::fill_n(if_commit_arr.get(), reply.append_keys_size(), false);

    assert(
        m_sys_config->CodeType == "UniLRC" ||
        m_sys_config->CodeType == "OptimalLRC" ||
        m_sys_config->CodeType == "UniformLRC" ||
        m_sys_config->CodeType == "AzureLRC" ||
        m_sys_config->CodeType == "LotusLRC" ||
        m_sys_config->CodeType == "HLRC" || m_sys_config->CodeType == "NLRC" ||
        m_sys_config->CodeType == "ALRC" || m_sys_config->CodeType == "OLRC");
    std::vector<int> data_block_num_per_group =
        ECProject::get_data_block_num_per_group(
            m_sys_config->k, m_sys_config->r, m_sys_config->z,
            m_sys_config->CodeType);
    std::vector<int> global_parity_block_num_per_group =
        ECProject::get_global_parity_block_num_per_group(
            m_sys_config->k, m_sys_config->r, m_sys_config->z,
            m_sys_config->CodeType);
    std::vector<int> local_parity_block_num_per_group =
        ECProject::get_local_parity_block_num_per_group(
            m_sys_config->k, m_sys_config->r, m_sys_config->z,
            m_sys_config->CodeType);
    // 对每个 group 检查：client 的 (data+global+local)*BlockSize 与 coordinator
    // 下发的 node_slice_sizes(i) 一致
    assert(static_cast<size_t>(reply.node_slice_sizes_size()) ==
               data_block_num_per_group.size() &&
           "group count mismatch");
    for (size_t i = 0; i < data_block_num_per_group.size(); i++) {
      size_t expected =
          static_cast<size_t>(data_block_num_per_group[i] +
                              global_parity_block_num_per_group[i] +
                              local_parity_block_num_per_group[i]) *
          static_cast<size_t>(m_sys_config->BlockSize);
      size_t actual =
          static_cast<size_t>(reply.node_slice_sizes(static_cast<int>(i)));
      assert(expected == actual &&
             "per-group slice size mismatch (client layout vs coordinator)");
    }
    std::vector<char *> data_ptr_array, global_parity_ptr_array,
        local_parity_ptr_array;
    split_for_set_data_and_parity(
        &reply, node_slice_data, data_block_num_per_group,
        global_parity_block_num_per_group, local_parity_block_num_per_group,
        data_ptr_array, global_parity_ptr_array, local_parity_ptr_array);
    std::vector<char *> parity_ptr_array;
    parity_ptr_array.insert(parity_ptr_array.end(),
                            global_parity_ptr_array.begin(),
                            global_parity_ptr_array.end());
    if (m_sys_config->CodeType == "HLRC") {
      std::vector<int> logical_local_order;
      if (m_sys_config->k == 64) {
        assert(m_sys_config->z == 6);
        logical_local_order = {0, 1, 3, 4, 2, 5};
      } else if (m_sys_config->k == 96) {
        assert(m_sys_config->z == 8);
        logical_local_order = {0, 1, 3, 4, 5, 7, 2, 6};
      } else {
        assert(m_sys_config->k == 128 && m_sys_config->z == 10);
        logical_local_order = {0, 1, 3, 4, 5, 6, 8, 9, 2, 7};
      }
      assert(local_parity_ptr_array.size() ==
             static_cast<size_t>(m_sys_config->z));
      assert(logical_local_order.size() == local_parity_ptr_array.size());
      for (int index : logical_local_order)
        parity_ptr_array.push_back(local_parity_ptr_array.at(index));
    } else {
      parity_ptr_array.insert(parity_ptr_array.end(),
                              local_parity_ptr_array.begin(),
                              local_parity_ptr_array.end());
    }
    if (m_sys_config->CodeType == "UniLRC") {
      // ECProject::encode_unilrc(m_sys_config->k, m_sys_config->r,
      // m_sys_config->z, reinterpret_cast<unsigned char
      // **>(data_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(global_parity_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(local_parity_ptr_array.data()), m_sys_config->BlockSize);
      ECProject::encode_unilrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "OptimalLRC") {
      ECProject::encode_optimal_lrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "UniformLRC") {
      ECProject::encode_uniform_lrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "AzureLRC") {
      ECProject::encode_azure_lrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "LotusLRC") {
      ECProject::encode_lotuslrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "HLRC") {
      ECProject::encode_hlrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "NLRC") {
      ECProject::encode_nlrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "ALRC") {
      ECProject::encode_alrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "OLRC") {
      ECProject::encode_olrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    }
    for (int i = 0; i < reply.append_keys_size(); i++) {
      threads.push_back(std::thread(
          &Client::async_append_to_proxies, this, node_slice_data[i],
          reply.append_keys(i), reply.node_slice_sizes(i), reply.proxyips(i),
          reply.proxyports(i), i, if_commit_arr.get()));
    }
    for (auto &thread : threads) {
      thread.join();
    }

    // check if all appends are successful
    bool all_true = std::all_of(if_commit_arr.get(),
                                if_commit_arr.get() + reply.append_keys_size(),
                                [](bool val) { return val == true; });

    if (all_true) {
      std::cout << "[SET437] Client " << m_clientID << " set successfully!"
                << std::endl;
      return true;
    } else {
      std::cout << "[SET441] Client " << m_clientID << " set failed!"
                << std::endl;
      return false;
    }
  }

  return false;
}

bool Client::sub_set(int block_num) {
  if (m_sys_config->CodeType == "HLRC") {
    std::cerr << "HLRC does not support sub_set" << std::endl;
    return false;
  }
  grpc::ClientContext get_proxy_ip_port;
  coordinator_proto::RequestProxyIPPort request;
  coordinator_proto::ReplyProxyIPsPorts reply;
  request.set_key(m_clientID);
  request.set_valuesizebytes(static_cast<size_t>(m_sys_config->BlockSize) *
                             static_cast<size_t>(block_num));
  request.set_append_mode("UNILRC_MODE");
  grpc::Status status =
      m_coordinator_ptr->uploadSubsetValue(&get_proxy_ip_port, request, &reply);

  if (!status.ok()) {
    std::cout << "[SET402] upload data failed!" << std::endl;
    return false;
  } else {
    std::vector<std::thread> threads;
    std::vector<char *> node_slice_data =
        m_toolbox->splitCharPointer(m_pre_allocated_buffer, &reply);
    std::unique_ptr<bool[]> if_commit_arr(new bool[reply.append_keys_size()]);
    std::fill_n(if_commit_arr.get(), reply.append_keys_size(), false);

    assert(m_sys_config->CodeType == "UniLRC" ||
           m_sys_config->CodeType == "OptimalLRC" ||
           m_sys_config->CodeType == "UniformLRC" ||
           m_sys_config->CodeType == "AzureLRC" ||
           m_sys_config->CodeType == "NLRC" ||
           m_sys_config->CodeType == "ALRC" ||
           m_sys_config->CodeType == "OLRC");
    std::vector<int> data_block_num_per_group =
        ECProject::get_data_block_num_per_group(
            m_sys_config->k, m_sys_config->r, m_sys_config->z,
            m_sys_config->CodeType);
    int capacity = block_num;
    for (int i = 0; i < data_block_num_per_group.size(); i++) {
      if (data_block_num_per_group[i] > capacity) {
        data_block_num_per_group[i] = capacity;
      }
      capacity -= data_block_num_per_group[i];
    }
    std::vector<int> global_parity_block_num_per_group =
        ECProject::get_global_parity_block_num_per_group(
            m_sys_config->k, m_sys_config->r, m_sys_config->z,
            m_sys_config->CodeType);
    std::vector<int> local_parity_block_num_per_group =
        ECProject::get_local_parity_block_num_per_group(
            m_sys_config->k, m_sys_config->r, m_sys_config->z,
            m_sys_config->CodeType);
    m_toolbox->remove_common_zeros(data_block_num_per_group,
                                   global_parity_block_num_per_group,
                                   local_parity_block_num_per_group);

    // 对每个 group 检查：client 的 (data+global+local)*BlockSize 与 coordinator
    // 下发的 node_slice_sizes(i) 一致
    assert(static_cast<size_t>(reply.node_slice_sizes_size()) ==
               data_block_num_per_group.size() &&
           "group count mismatch (sub_set)");
    for (size_t i = 0; i < data_block_num_per_group.size(); i++) {
      size_t expected =
          static_cast<size_t>(data_block_num_per_group[i] +
                              global_parity_block_num_per_group[i] +
                              local_parity_block_num_per_group[i]) *
          static_cast<size_t>(m_sys_config->BlockSize);
      size_t actual =
          static_cast<size_t>(reply.node_slice_sizes(static_cast<int>(i)));
      assert(expected == actual && "per-group slice size mismatch (client "
                                   "layout vs coordinator, sub_set)");
    }

    std::vector<char *> data_ptr_array, global_parity_ptr_array,
        local_parity_ptr_array;
    split_for_set_data_and_parity(
        &reply, node_slice_data, data_block_num_per_group,
        global_parity_block_num_per_group, local_parity_block_num_per_group,
        data_ptr_array, global_parity_ptr_array, local_parity_ptr_array);
    std::vector<char *> parity_ptr_array;
    parity_ptr_array.insert(parity_ptr_array.end(),
                            global_parity_ptr_array.begin(),
                            global_parity_ptr_array.end());
    parity_ptr_array.insert(parity_ptr_array.end(),
                            local_parity_ptr_array.begin(),
                            local_parity_ptr_array.end());
    if (m_sys_config->CodeType == "UniLRC") {
      // ECProject::encode_unilrc(m_sys_config->k, m_sys_config->r,
      // m_sys_config->z, reinterpret_cast<unsigned char
      // **>(data_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(global_parity_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(local_parity_ptr_array.data()), m_sys_config->BlockSize);
      ECProject::partial_encode_unilrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "OptimalLRC") {
      // ECProject::encode_optimal_lrc(m_sys_config->k, m_sys_config->r,
      // m_sys_config->z, reinterpret_cast<unsigned char
      // **>(data_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(global_parity_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(local_parity_ptr_array.data()), m_sys_config->BlockSize);
      ECProject::partial_encode_optimal_lrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "UniformLRC") {
      // ECProject::encode_uniform_lrc(m_sys_config->k, m_sys_config->r,
      // m_sys_config->z, reinterpret_cast<unsigned char
      // **>(data_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(global_parity_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(local_parity_ptr_array.data()), m_sys_config->BlockSize);
      ECProject::partial_encode_uniform_lrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "AzureLRC") {
      // ECProject::encode_azure_lrc(m_sys_config->k, m_sys_config->r,
      // m_sys_config->z, reinterpret_cast<unsigned char
      // **>(data_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(global_parity_ptr_array.data()), reinterpret_cast<unsigned char
      // **>(local_parity_ptr_array.data()), m_sys_config->BlockSize);
      ECProject::partial_encode_azure_lrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "NLRC") {
      ECProject::partial_encode_nlrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "ALRC") {
      ECProject::partial_encode_alrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    } else if (m_sys_config->CodeType == "OLRC") {
      ECProject::partial_encode_olrc(
          m_sys_config->k, m_sys_config->r, m_sys_config->z, block_num,
          reinterpret_cast<unsigned char **>(data_ptr_array.data()),
          reinterpret_cast<unsigned char **>(parity_ptr_array.data()),
          m_sys_config->BlockSize);
    }
    for (int i = 0; i < reply.append_keys_size(); i++) {
      threads.push_back(std::thread(
          &Client::async_append_to_proxies, this, node_slice_data[i],
          reply.append_keys(i), reply.node_slice_sizes(i), reply.proxyips(i),
          reply.proxyports(i), i, if_commit_arr.get()));
    }
    for (auto &thread : threads) {
      thread.join();
    }

    // check if all appends are successful
    bool all_true = std::all_of(if_commit_arr.get(),
                                if_commit_arr.get() + reply.append_keys_size(),
                                [](bool val) { return val == true; });

    if (all_true) {
      return true;
    } else {
      std::cout << "[SET441] Client " << m_clientID << " set failed!"
                << std::endl;
      return false;
    }
  }

  return false;
}

std::shared_ptr<char[]> Client::get_degraded_read_block_breakdown(
    int stripe_id, int failed_block_id, double &total_time,
    double &disk_io_time, double &network_time, double &decode_time) {
  std::chrono::high_resolution_clock::time_point start =
      std::chrono::high_resolution_clock::now();
  unsigned int block_size = m_sys_config->BlockSize;
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(std::to_string(stripe_id) + "_" +
                  std::to_string(failed_block_id));
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);
  coordinator_proto::DegradedReadReply reply;
  std::chrono::high_resolution_clock::time_point grpc_notify;
  std::thread t([&context, &request, &reply, &grpc_notify, this]() {
    grpc_notify = std::chrono::high_resolution_clock::now();
    grpc::Status status = m_coordinator_ptr->getDegradedReadBlockBreakdown(
        &context, request, &reply);
    if (!status.ok()) {
      std::cout << "[Client] degraded read failed!" << std::endl;
    }
  });
  asio::ip::tcp::socket socket(io_context);
  acceptor.accept(socket);
  std::chrono::high_resolution_clock::time_point receive_start =
      std::chrono::high_resolution_clock::now();
  asio::error_code error;
  std::shared_ptr<char[]> buf(new char[block_size]);
  // std::cout << "start to read" << std::endl;
  size_t len = asio::read(socket, asio::buffer(buf.get(), block_size), error);
  if (len != block_size) {
    std::cout << "[Error] len != block_size: " << len << std::endl;
    return nullptr;
  }
  asio::error_code ignore_ec;
  socket.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
  socket.close(ignore_ec);
  std::chrono::high_resolution_clock::time_point end =
      std::chrono::high_resolution_clock::now();
  total_time =
      std::chrono::duration_cast<std::chrono::duration<double>>(end - start)
          .count();
  t.join();
  disk_io_time = reply.disk_io_time();
  network_time = reply.network_time();
  decode_time = reply.decode_time();
  network_time += std::chrono::duration_cast<std::chrono::duration<double>>(
                      end - receive_start)
                      .count();
  double coordinator_gRPC_delay =
      (reply.grpc_start_time() -
       std::chrono::duration_cast<std::chrono::duration<double>>(
           grpc_notify.time_since_epoch())
           .count());
  network_time += coordinator_gRPC_delay;
  // std::cout << "[Client] degraded read success!" << std::endl;
  return buf;
}

std::shared_ptr<char[]> Client::get_degraded_read_block(int stripe_id,
                                                        int failed_block_id) {
  unsigned int block_size = m_sys_config->BlockSize;
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(std::to_string(stripe_id) + "_" +
                  std::to_string(failed_block_id));
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);
  coordinator_proto::DegradedReadReply reply;
  std::thread t([&context, &request, &reply, this]() {
    grpc::Status status =
        m_coordinator_ptr->getDegradedReadBlock(&context, request, &reply);
    if (!status.ok()) {
      std::cout << "[Client] degraded read failed!" << std::endl;
    }
  });
  asio::ip::tcp::socket socket(io_context);
  acceptor.accept(socket);
  asio::error_code error;
  std::shared_ptr<char[]> buf(new char[block_size]);
  // std::cout << "start to read" << std::endl;
  size_t len = asio::read(socket, asio::buffer(buf.get(), block_size), error);
  if (len != block_size) {
    std::cout << "[Error] len != block_size: " << len << std::endl;
    return nullptr;
  }
  asio::error_code ignore_ec;
  socket.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
  socket.close(ignore_ec);
  t.join();
  // std::cout << "[Client] degraded read success!" << std::endl;
  return buf;
}

bool Client::recovery(int stripe_id, int failed_block_id) {
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(std::to_string(stripe_id) + "_" +
                  std::to_string(failed_block_id));
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);

  coordinator_proto::RecoveryReply reply;
  grpc::Status status =
      m_coordinator_ptr->getRecovery(&context, request, &reply);

  if (!status.ok()) {
    std::cout << "[Client] recovery failed!" << std::endl;
    return false;
  }

  return true;
}

bool Client::repair_boost_block(int stripe_id, int failed_block_id,
                                double &recovery_time,
                                const std::string &transport,
                                std::string *effective_transport, uint32_t rp_slice_size,
                                uint32_t *effective_rp_slice_size) {
  if (rp_slice_size > kRpMaxSliceSize) {
    std::cerr << "[Client] RP slice size exceeds " << kRpMaxSliceSize
              << " bytes" << std::endl;
    return false;
  }
  grpc::ClientContext context;
  coordinator_proto::CustomRecoveryRequest request;
  request.set_stripe_id(stripe_id);
  request.set_failed_block_id(failed_block_id);
  request.set_transport(proto_repair_transport(transport));
  request.set_rp_slice_size(rp_slice_size);

  coordinator_proto::RecoveryReply reply;
  grpc::Status status =
      m_coordinator_ptr->customRecovery(&context, request, &reply);
  recovery_time = reply.custom_recovery_time();
  if (effective_transport != nullptr)
    *effective_transport = reply.effective_transport();
  if (effective_rp_slice_size != nullptr)
    *effective_rp_slice_size = reply.effective_rp_slice_size();
  if (!status.ok()) {
    std::cout << "[Client] RepairBoost recovery failed: "
              << status.error_message() << std::endl;
    return false;
  }
  return true;
}

bool Client::recovery_with_sources(int stripe_id, int failed_block_id,
                                   const std::vector<int> &source_block_ids,
                                   double &recovery_time,
                                   const std::string &transport,
                                   std::string *effective_transport, uint32_t rp_slice_size,
                                   uint32_t *effective_rp_slice_size,
                                   PprStageBreakdown *ppr_breakdown) {
  if (rp_slice_size > kRpMaxSliceSize) {
    std::cerr << "[Client] RP slice size exceeds " << kRpMaxSliceSize
              << " bytes" << std::endl;
    return false;
  }
  grpc::ClientContext context;
  coordinator_proto::CustomRecoveryRequest request;
  request.set_stripe_id(stripe_id);
  request.set_failed_block_id(failed_block_id);
  request.set_transport(proto_repair_transport(transport));
  request.set_rp_slice_size(rp_slice_size);
  for (int block_id : source_block_ids)
    request.add_source_block_ids(block_id);

  coordinator_proto::RecoveryReply reply;
  grpc::Status status =
      m_coordinator_ptr->customRecovery(&context, request, &reply);
  recovery_time = reply.custom_recovery_time();
  if (effective_transport != nullptr)
    *effective_transport = reply.effective_transport();
  if (effective_rp_slice_size != nullptr)
    *effective_rp_slice_size = reply.effective_rp_slice_size();
  if (ppr_breakdown != nullptr) {
    ppr_breakdown->prepare_time = reply.ppr_prepare_time();
    ppr_breakdown->round_times.assign(reply.ppr_round_times().begin(),
                                      reply.ppr_round_times().end());
    ppr_breakdown->finalize_time = reply.ppr_finalize_time();
    ppr_breakdown->cleanup_time = reply.ppr_cleanup_time();
  }
  if (!status.ok()) {
    std::cout << "[Client] custom recovery failed: " << status.error_message()
              << std::endl;
    return false;
  }
  return true;
}

bool Client::multi_recovery_with_sources(
    int stripe_id, const std::vector<std::vector<int>> &failed_block_ids,
    const std::vector<std::vector<int>> &source_block_ids,
    double &recovery_time, bool optimal_g0_d0_chain,
    std::vector<double> *task_recovery_times,
    MultiRecoveryBreakdown *breakdown, const std::string &transport,
    std::string *effective_transport, uint32_t rp_slice_size,
    uint32_t *effective_rp_slice_size) {
  recovery_time = 0.0;
  if (rp_slice_size > kRpMaxSliceSize) {
    std::cerr << "[Client] RP slice size exceeds " << kRpMaxSliceSize
              << " bytes" << std::endl;
    return false;
  }
  if (task_recovery_times != nullptr)
    task_recovery_times->clear();
  if (breakdown != nullptr)
    *breakdown = MultiRecoveryBreakdown{};
  if (failed_block_ids.size() != source_block_ids.size() ||
      failed_block_ids.empty())
    return false;

  grpc::ClientContext context;
  coordinator_proto::CustomDoubleRecoveryRequest request;
  request.set_stripe_id(stripe_id);
  request.set_optimal_g0_d0_chain(optimal_g0_d0_chain);
  request.set_transport(proto_repair_transport(transport));
  request.set_rp_slice_size(rp_slice_size);
  for (size_t i = 0; i < failed_block_ids.size(); ++i) {
    auto *task = request.add_tasks();
    for (int block_id : failed_block_ids[i])
      task->add_failed_block_ids(block_id);
    for (int block_id : source_block_ids[i])
      task->add_source_block_ids(block_id);
  }

  coordinator_proto::RecoveryReply reply;
  grpc::Status status =
      m_coordinator_ptr->customDoubleRecovery(&context, request, &reply);
  recovery_time = reply.custom_recovery_time();
  if (effective_transport != nullptr)
    *effective_transport = reply.effective_transport();
  if (effective_rp_slice_size != nullptr)
    *effective_rp_slice_size = reply.effective_rp_slice_size();
  if (!status.ok()) {
    std::cout << "[Client] custom multi recovery failed: "
              << status.error_message() << std::endl;
    return false;
  }
  if (task_recovery_times != nullptr)
    task_recovery_times->assign(reply.custom_task_recovery_times().begin(),
                                reply.custom_task_recovery_times().end());
  if (breakdown != nullptr) {
    breakdown->source_read_time = reply.source_read_time();
    breakdown->coefficient_solve_time = reply.coefficient_solve_time();
    breakdown->avx2_encode_time = reply.avx2_encode_time();
    breakdown->per_output_write_back_times.assign(
        reply.per_output_write_back_times().begin(),
        reply.per_output_write_back_times().end());
  }
  return true;
}

bool Client::double_recovery_with_sources(
    int stripe_id, const std::vector<std::vector<int>> &failed_block_ids,
    const std::vector<std::vector<int>> &source_block_ids,
    double &recovery_time, bool optimal_g0_d0_chain,
    const std::string &transport, std::string *effective_transport,
    uint32_t rp_slice_size, uint32_t *effective_rp_slice_size) {
  return multi_recovery_with_sources(stripe_id, failed_block_ids,
                                     source_block_ids, recovery_time,
                                     optimal_g0_d0_chain, nullptr, nullptr,
                                     transport, effective_transport,
                                     rp_slice_size, effective_rp_slice_size);
}

bool Client::recovery_breakdown(int stripe_id, int failed_block_id,
                                double &disk_read_time, double &network_time,
                                double &decode_time, double &disk_write_time) {
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(std::to_string(stripe_id) + "_" +
                  std::to_string(failed_block_id));
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);

  coordinator_proto::RecoveryReply reply;
  std::chrono::high_resolution_clock::time_point grpc_notify =
      std::chrono::high_resolution_clock::now();
  grpc::Status status =
      m_coordinator_ptr->getRecoveryBreakdown(&context, request, &reply);

  if (!status.ok()) {
    std::cout << "[Client] recovery failed!" << std::endl;
    return false;
  }
  disk_read_time = reply.disk_read_time();
  network_time = reply.network_time();
  decode_time = reply.decode_time();
  double coordinator_gRPC_delay =
      (reply.grpc_start_time() -
       std::chrono::duration_cast<std::chrono::duration<double>>(
           grpc_notify.time_since_epoch())
           .count());
  network_time += coordinator_gRPC_delay;
  disk_write_time = reply.disk_write_time();

  return true;
}

bool Client::repair_boost_node(int node_id, int &block_num,
                               double &recovery_time, std::string *error,
                               const std::string &transport,
                               std::string *effective_transport, uint32_t rp_slice_size,
                               uint32_t *effective_rp_slice_size) {
  block_num = 0;
  if (rp_slice_size > kRpMaxSliceSize) {
    if (error != nullptr)
      *error = "RP slice size exceeds " + std::to_string(kRpMaxSliceSize) +
               " bytes";
    std::cerr << "[Client] RP slice size exceeds " << kRpMaxSliceSize
              << " bytes" << std::endl;
    return false;
  }
  recovery_time = 0.0;
  grpc::ClientContext context;
  coordinator_proto::NodeIdFromClient request;
  request.set_node_id(node_id);
  request.set_transport(proto_repair_transport(transport));
  request.set_rp_slice_size(rp_slice_size);

  coordinator_proto::RepBlockNum reply;
  grpc::Status status =
      m_coordinator_ptr->fullNodeRecovery(&context, request, &reply);
  if (!status.ok()) {
    const std::string message =
        "full node recovery RPC failed: code=" +
        std::to_string(static_cast<int>(status.error_code())) +
        ", message=" + status.error_message();
    if (error != nullptr)
      *error = message;
    std::cerr << "[Client] " << message << std::endl;
    return false;
  }
  block_num = reply.block_num();
  recovery_time = reply.custom_recovery_time();
  if (effective_transport != nullptr)
    *effective_transport = reply.effective_transport();
  if (effective_rp_slice_size != nullptr)
    *effective_rp_slice_size = reply.effective_rp_slice_size();
  return true;
}

int Client::recovery_full_node(int node_id) {
  int block_num = 0;
  double recovery_time = 0.0;
  return repair_boost_node(node_id, block_num, recovery_time) ? block_num : 0;
}

int Client::recovery_two_nodes(int node_id_0, int node_id_1) {
  grpc::ClientContext context;
  coordinator_proto::TwoNodeIdsFromClient request;
  request.set_node_id_0(node_id_0);
  request.set_node_id_1(node_id_1);

  coordinator_proto::RepBlockNum reply;
  grpc::Status status =
      m_coordinator_ptr->twoNodeRecovery(&context, request, &reply);
  if (!status.ok()) {
    std::cout << "[Client] recovery two nodes failed!" << std::endl;
    return -1;
  }
  return reply.block_num();
}

std::shared_ptr<char[]> Client::get(std::string key, size_t &data_size) {
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(key);
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);

  coordinator_proto::ReplyProxyIPsPorts reply;
  // std::cout << "getting stripe" << std::endl;
  grpc::Status status = m_coordinator_ptr->getStripe(&context, request, &reply);

  if (!status.ok()) {
    std::cout << "[Client] get stripe failed!" << std::endl;
    return nullptr;
  }

  int data_block_num = m_sys_config->k;
  int block_size = m_sys_config->BlockSize;
  data_size =
      static_cast<size_t>(data_block_num) * static_cast<size_t>(block_size);

  std::shared_ptr<char[]> data_ptr_array(new char[data_size]);

  std::vector<std::thread> threads;
  for (int i = 0; i < data_block_num; i++) {
    threads.push_back(std::thread([this, i, data_ptr_array,
                                   block_size]() mutable {
      asio::io_context io_context;
      asio::ip::tcp::socket socket_data(io_context);
      this->acceptor.accept(socket_data);
      uint32_t block_id;
      asio::read(socket_data, asio::buffer(&block_id, sizeof(uint32_t)));
      asio::error_code error;
      size_t len = asio::read(
          socket_data,
          asio::buffer(data_ptr_array.get() +
                           block_id * static_cast<size_t>(block_size),
                       block_size),
          error);
      if (len != block_size) {
        std::cout << "[Client] get stripe block failed!" << std::endl;
      }
      asio::error_code ignore_ec;
      socket_data.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
      socket_data.close(ignore_ec);
    }));
  }

  for (auto &thread : threads) {
    thread.join();
  }

  return data_ptr_array;
}

std::shared_ptr<char[]> Client::maintenance_read(
    int stripe_id, const std::vector<int> &failed_data_block_ids,
    const std::vector<int> &global_batch_block_ids, size_t &data_size) {
  grpc::ClientContext context;
  coordinator_proto::MaintenanceReadRequest request;
  request.set_stripe_id(stripe_id);
  for (int bid : failed_data_block_ids)
    request.add_failed_data_block_ids(bid);
  for (int bid : global_batch_block_ids)
    request.add_global_batch_block_ids(bid);
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);

  coordinator_proto::RecoveryReply reply;
  // The coordinator dispatches the work and returns immediately; the proxies
  // (surviving block reads + dest reconstruction) then connect back to us.
  // Issue the RPC in a side thread so we can accept those connections
  // concurrently.
  bool rpc_ok = true;
  std::thread notify_thread([&context, &request, &reply, this, &rpc_ok]() {
    grpc::Status status =
        m_coordinator_ptr->maintenanceReadStripe(&context, request, &reply);
    if (!status.ok()) {
      rpc_ok = false;
      std::cout << "[Client] maintenance read failed!" << std::endl;
    }
  });

  int data_block_num = m_sys_config->k;
  int block_size = m_sys_config->BlockSize;
  data_size =
      static_cast<size_t>(data_block_num) * static_cast<size_t>(block_size);
  std::shared_ptr<char[]> data_ptr_array(new char[data_size]);

  std::vector<std::thread> threads;
  for (int i = 0; i < data_block_num; i++) {
    threads.push_back(std::thread([this, data_ptr_array, block_size]() mutable {
      asio::io_context io_context;
      asio::ip::tcp::socket socket_data(io_context);
      this->acceptor.accept(socket_data);
      uint32_t block_id;
      asio::read(socket_data, asio::buffer(&block_id, sizeof(uint32_t)));
      asio::error_code error;
      size_t len =
          asio::read(socket_data,
                     asio::buffer(data_ptr_array.get() +
                                      static_cast<size_t>(block_id) *
                                          static_cast<size_t>(block_size),
                                  block_size),
                     error);
      if (len != static_cast<size_t>(block_size)) {
        std::cout << "[Client] maintenance read block failed!" << std::endl;
      }
      asio::error_code ignore_ec;
      socket_data.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
      socket_data.close(ignore_ec);
    }));
  }

  for (auto &thread : threads) {
    thread.join();
  }
  notify_thread.join();
  if (!rpc_ok) {
    return nullptr;
  }
  if (reply.maintenance_fell_back()) {
    std::cout << "[Client] maintenance read FELL BACK to all-global "
                 "single-round decode"
              << " (reason: " << reply.maintenance_note()
              << "); measured numbers are post-fallback." << std::endl;
  }
  return data_ptr_array;
}

// for workload
std::shared_ptr<char[]> Client::get_blocks(int start_block_id,
                                           int end_block_id) {
  grpc::ClientContext context;
  coordinator_proto::BlockIDsAndClientIP request;
  request.set_start_block_id(start_block_id);
  request.set_end_block_id(end_block_id);
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);

  coordinator_proto::ReplyProxyIPsPorts reply;
  bool is_get_blocks = false;
  std::thread notify_thread(
      [&context, &request, &reply, this, &is_get_blocks]() {
        grpc::Status status;
        status = m_coordinator_ptr->getBlocks(&context, request, &reply);
        if (status.ok()) {
          is_get_blocks = true;
        } else {
          std::cout << "[Client] get blocks failed!" << std::endl;
        }
      });

  int block_num = end_block_id - start_block_id + 1;
  int block_size = m_sys_config->BlockSize;
  // char * data_ptr_array = new char[static_cast<size_t>(block_num) *
  // static_cast<size_t>(block_size)];
  std::shared_ptr<char[]> data_ptr_array(
      new char[static_cast<size_t>(block_num) *
               static_cast<size_t>(block_size)]);
  char *data_ptr_array_raw = data_ptr_array.get();
  std::vector<std::thread> threads;
  for (int i = 0; i < block_num; i++) {
    threads.push_back(std::thread(([this, &reply, i, data_ptr_array_raw,
                                    block_size]() mutable {
      asio::io_context io_context;
      asio::ip::tcp::socket socket_data(io_context);
      this->acceptor.accept(socket_data);
      uint32_t block_id;
      asio::read(socket_data, asio::buffer(&block_id, sizeof(uint32_t)));
      asio::error_code error;
      size_t len = asio::read(
          socket_data,
          asio::buffer(data_ptr_array_raw +
                           block_id * static_cast<size_t>(block_size),
                       block_size),
          error);
      if (len != block_size) {
        std::cout << "[Client] get blocks failed!" << std::endl;
      }
      asio::error_code ignore_ec;
      socket_data.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
      socket_data.close(ignore_ec);
    })));
  }
  for (auto &thread : threads) {
    thread.join();
  }
  notify_thread.join();
  if (!is_get_blocks) {
    std::cout << "[Client] get blocks failed!" << std::endl;
    return nullptr;
  }
  // std::cout << "[Client] get blocks success!" << std::endl;

  return data_ptr_array;
}

std::shared_ptr<char[]> Client::get_degraded_read_blocks(int start_block_id,
                                                         int end_block_id) {
  grpc::ClientContext context;
  coordinator_proto::BlockIDsAndClientIP request;
  request.set_start_block_id(start_block_id);
  request.set_end_block_id(end_block_id);
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);

  coordinator_proto::ReplyProxyIPsPorts reply;
  bool is_get_blocks = false;
  std::thread notify_thread(
      [&context, &request, &reply, this, &is_get_blocks]() {
        grpc::Status status;
        status =
            m_coordinator_ptr->getDegradedReadBlocks(&context, request, &reply);
        if (status.ok()) {
          is_get_blocks = true;
        } else {
          std::cout << "[Client] get blocks failed!" << std::endl;
        }
      });

  int block_num = end_block_id - start_block_id + 1;
  int block_size = m_sys_config->BlockSize;
  // char * data_ptr_array = new char[static_cast<size_t>(block_num) *
  // static_cast<size_t>(block_size)];
  std::shared_ptr<char[]> data_ptr_array(
      new char[static_cast<size_t>(block_num) *
               static_cast<size_t>(block_size)]);
  char *data_ptr_array_raw = data_ptr_array.get();
  std::vector<std::thread> threads;
  for (int i = 0; i < block_num; i++) {
    threads.push_back(std::thread(([this, &reply, i, data_ptr_array_raw,
                                    block_size]() mutable {
      asio::io_context io_context;
      asio::ip::tcp::socket socket_data(io_context);
      this->acceptor.accept(socket_data);
      uint32_t block_id;
      asio::read(socket_data, asio::buffer(&block_id, sizeof(uint32_t)));
      asio::error_code error;
      size_t len = asio::read(
          socket_data,
          asio::buffer(data_ptr_array_raw +
                           block_id * static_cast<size_t>(block_size),
                       block_size),
          error);
      if (len != block_size) {
        std::cout << "[Client] get blocks failed!" << std::endl;
      }
      asio::error_code ignore_ec;
      socket_data.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
      socket_data.close(ignore_ec);
    })));
  }
  for (auto &thread : threads) {
    thread.join();
  }
  notify_thread.join();
  if (!is_get_blocks) {
    std::cout << "[Client] get blocks failed!" << std::endl;
    return nullptr;
  }
  // std::cout << "[Client] get blocks success!" << std::endl;

  return data_ptr_array;
}

/*
  Function: get
  1. send the get request including the information of key and clientipport to
  the coordinator
  2. accept the value transferred from the proxy
*/
bool Client::get(std::string key, std::string &value) {
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(key);
  request.set_clientip(m_clientIPForGet);
  request.set_clientport(m_clientPortForGet);
  // request
  coordinator_proto::RepIfGetSuccess reply;
  grpc::Status status = m_coordinator_ptr->getValue(&context, request, &reply);
  asio::ip::tcp::socket socket_data(io_context);
  int value_size = reply.valuesizebytes();
  acceptor.accept(socket_data);
  asio::error_code error;
  std::vector<char> buf_key(key.size());
  std::vector<char> buf(value_size);
  // read from socket
  size_t len =
      asio::read(socket_data, asio::buffer(buf_key, key.size()), error);
  int flag = 1;
  for (int i = 0; i < int(key.size()); i++) {
    if (key[i] != buf_key[i]) {
      flag = 0;
    }
  }
  if (flag) {
    len = asio::read(socket_data, asio::buffer(buf, value_size), error);
  } else {
    std::cout << "[GET] key not matches!" << std::endl;
  }
  asio::error_code ignore_ec;
  socket_data.shutdown(asio::ip::tcp::socket::shutdown_receive, ignore_ec);
  socket_data.close(ignore_ec);
  if (flag) {
    std::cout << "[GET] get key: " << buf_key.data() << " ,valuesize: " << len
              << std::endl;
  }
  value = std::string(buf.data(), buf.size());
  return true;
}

/*
  Function: delete
  1. send the get request including the information of key to the coordinator
*/
bool Client::delete_key(std::string key) {
  grpc::ClientContext context;
  coordinator_proto::KeyFromClient request;
  request.set_key(key);
  coordinator_proto::RepIfDeling reply;
  grpc::Status status = m_coordinator_ptr->delByKey(&context, request, &reply);
  if (status.ok()) {
    if (reply.ifdeling()) {
      std::cout << "[DEL] deleting " << key << std::endl;
    } else {
      std::cout << "[DEL] delete failed!" << std::endl;
    }
  }
  // check if metadata is saved successfully
  grpc::ClientContext check_commit;
  coordinator_proto::AskIfSuccess req;
  req.set_key(key);
  ECProject::OpperateType opp = DEL;
  req.set_opp(opp);
  req.set_stripe_id(-1);
  coordinator_proto::RepIfSuccess rep;
  grpc::Status stat;
  stat = m_coordinator_ptr->checkCommitAbort(&check_commit, req, &rep);
  if (stat.ok()) {
    if (rep.ifcommit()) {
      return true;
    } else {
      std::cout << "[DEL]" << key << " not delete!!!!!";
    }
  } else {
    std::cout << "[DEL]" << key << " Fail to check!!!!!";
  }
  return false;
}

bool Client::delete_stripe(int stripe_id) {
  grpc::ClientContext context;
  coordinator_proto::StripeIdFromClient request;
  request.set_stripe_id(stripe_id);
  coordinator_proto::RepIfDeling reply;
  grpc::Status status =
      m_coordinator_ptr->delByStripe(&context, request, &reply);
  if (status.ok()) {
    if (reply.ifdeling()) {
      std::cout << "[DEL] deleting Stripe " << stripe_id << std::endl;
    } else {
      std::cout << "[DEL] delete failed!" << std::endl;
    }
  }
  // check if metadata is saved successfully
  grpc::ClientContext check_commit;
  coordinator_proto::AskIfSuccess req;
  req.set_key("");
  ECProject::OpperateType opp = DEL;
  req.set_opp(opp);
  req.set_stripe_id(stripe_id);
  coordinator_proto::RepIfSuccess rep;
  grpc::Status stat;
  stat = m_coordinator_ptr->checkCommitAbort(&check_commit, req, &rep);
  if (stat.ok()) {
    if (rep.ifcommit()) {
      return true;
    } else {
      std::cout << "[DEL] Stripe" << stripe_id << " not delete!!!!!";
    }
  } else {
    std::cout << "[DEL] Stripe" << stripe_id << " Fail to check!!!!!";
  }
  return false;
}

bool Client::delete_all_stripes() {
  grpc::ClientContext context;
  coordinator_proto::RepStripeIds rep;
  coordinator_proto::RequestToCoordinator req;
  grpc::Status status = m_coordinator_ptr->listStripes(&context, req, &rep);
  if (status.ok()) {
    std::cout << "Deleting all stripes!" << std::endl;
    for (int i = 0; i < int(rep.stripe_ids_size()); i++) {
      delete_stripe(rep.stripe_ids(i));
    }
    return true;
  }
  return false;
}

bool Client::list_stripes(std::vector<int> &ids, std::string *error) {
  ids.clear();
  grpc::ClientContext context;
  coordinator_proto::RequestToCoordinator request;
  request.set_name(m_clientID);
  coordinator_proto::RepStripeIds reply;
  grpc::Status status =
      m_coordinator_ptr->listStripes(&context, request, &reply);
  if (!status.ok()) {
    const std::string message =
        "[Client] list stripes failed: " + status.error_message();
    if (error != nullptr)
      *error = message;
    else
      std::cout << message << std::endl;
    return false;
  }
  ids.assign(reply.stripe_ids().begin(), reply.stripe_ids().end());
  if (error != nullptr)
    error->clear();
  return true;
}

std::vector<int> Client::list_stripes() {
  std::vector<int> ids;
  list_stripes(ids);
  return ids;
}

std::vector<int> Client::get_parameters() {
  std::vector<int> parameters;
  parameters.push_back(m_sys_config->k);
  parameters.push_back(m_sys_config->r);
  parameters.push_back(m_sys_config->z);
  parameters.push_back(m_sys_config->BlockSize);
  if (m_sys_config->CodeType == "AzureLRC") {
    parameters.push_back(0);
  } else if (m_sys_config->CodeType == "OptimalLRC") {
    parameters.push_back(1);
  } else if (m_sys_config->CodeType == "UniformLRC") {
    parameters.push_back(2);
  } else if (m_sys_config->CodeType == "UniLRC") {
    parameters.push_back(3);
  } else if (m_sys_config->CodeType == "LotusLRC") {
    parameters.push_back(4);
  } else {
    std::cout << "[Client] CodeType not supported!" << std::endl;
    return {};
  }
  return parameters;
}

bool Client::decode_test(int stripe_id, int failed_block_id,
                         std::string client_ip, int client_port,
                         double &decode_time) {
  grpc::ClientContext context;
  coordinator_proto::KeyAndClientIP request;
  request.set_key(std::to_string(stripe_id) + "_" +
                  std::to_string(failed_block_id));
  request.set_clientip(client_ip);
  request.set_clientport(client_port);

  coordinator_proto::DegradedReadReply reply;
  grpc::Status status =
      m_coordinator_ptr->decodeTest(&context, request, &reply);
  decode_time = reply.decode_time();
  if (!status.ok()) {
    std::cout << "[Client] decode test failed!" << std::endl;
    return false;
  }
  return true;
}

bool Client::call_global_recovery(int stripe_id,
                                  const std::vector<int> &all_failed_block_ids,
                                  const std::vector<int> &recovery_block_ids) {
  grpc::ClientContext context;
  coordinator_proto::StripeIdAndBlockIDsFromClient request;
  request.set_stripe_id(stripe_id);
  for (int bid : all_failed_block_ids)
    request.add_block_ids(bid);
  for (int bid : recovery_block_ids)
    request.add_recovery_block_ids(bid);
  coordinator_proto::RecoveryReply reply;
  grpc::Status status =
      m_coordinator_ptr->globalRecovery(&context, request, &reply);
  if (!status.ok()) {
    std::cout << "[Client] global recovery failed!" << std::endl;
    return false;
  }
  return true;
}

namespace {
struct RecoveryBreakdownTimes {
  double disk_read = 0.0;
  double network = 0.0;
  double decode = 0.0;
  double disk_write = 0.0;

  void set_from(double dr, double nw, double dc, double dw) {
    disk_read = dr;
    network = nw;
    decode = dc;
    disk_write = dw;
  }

  void absorb_max(const RecoveryBreakdownTimes &other) {
    disk_read = std::max(disk_read, other.disk_read);
    network = std::max(network, other.network);
    decode = std::max(decode, other.decode);
    disk_write = std::max(disk_write, other.disk_write);
  }

  void absorb_sum(const RecoveryBreakdownTimes &other) {
    disk_read += other.disk_read;
    network += other.network;
    decode += other.decode;
    disk_write += other.disk_write;
  }
};
} // namespace

bool Client::call_global_recovery_breakdown(
    int stripe_id, const std::vector<int> &all_failed_block_ids,
    const std::vector<int> &recovery_block_ids, double &disk_read_time,
    double &network_time, double &decode_time, double &disk_write_time) {
  grpc::ClientContext context;
  coordinator_proto::StripeIdAndBlockIDsFromClient request;
  request.set_stripe_id(stripe_id);
  for (int bid : all_failed_block_ids)
    request.add_block_ids(bid);
  for (int bid : recovery_block_ids)
    request.add_recovery_block_ids(bid);
  coordinator_proto::RecoveryReply reply;
  std::chrono::high_resolution_clock::time_point grpc_notify =
      std::chrono::high_resolution_clock::now();
  grpc::Status status =
      m_coordinator_ptr->globalRecoveryBreakdown(&context, request, &reply);
  if (!status.ok()) {
    std::cout << "[Client] global recovery breakdown failed! code="
              << static_cast<int>(status.error_code())
              << " msg=" << status.error_message() << std::endl;
    return false;
  }
  double coordinator_gRPC_delay =
      reply.grpc_start_time() -
      std::chrono::duration_cast<std::chrono::duration<double>>(
          grpc_notify.time_since_epoch())
          .count();
  disk_read_time = reply.disk_read_time();
  network_time = reply.network_time() + coordinator_gRPC_delay;
  decode_time = reply.decode_time();
  disk_write_time = reply.disk_write_time();
  return true;
}

bool Client::multi_block_recovery_breakdown(
    int stripe_id, std::vector<int> all_failed_block_ids,
    double &disk_read_time, double &network_time, double &decode_time,
    double &disk_write_time, const std::vector<int> &recovery_block_ids) {
  RecoveryBreakdownTimes total;
  if (all_failed_block_ids.size() != 2) {
    if (!call_global_recovery_breakdown(
            stripe_id, all_failed_block_ids, recovery_block_ids, disk_read_time,
            network_time, decode_time, disk_write_time))
      return false;
    return true;
  }

  const int f0 = all_failed_block_ids[0];
  const int f1 = all_failed_block_ids[1];
  const std::string &code_type = m_sys_config->CodeType;
  const int k = m_sys_config->k;
  const int r = m_sys_config->r;
  const int z = m_sys_config->z;

  ECProject::TwoBlockRecoveryMode mode =
      ECProject::select_two_block_recovery_mode(code_type, k, r, z, f0, f1);

  switch (mode) {
  case ECProject::TwoBlockRecoveryMode::TwoSingleBlock: {
    int d0 = recovery_dest_node(stripe_id, f0);
    int d1 = recovery_dest_node(stripe_id, f1);
    if (d0 >= 0 && d1 >= 0 && d0 != d1) {
      RecoveryBreakdownTimes t0, t1;
      bool ok0 = false, ok1 = false;
      std::thread th0([&]() {
        double dr, nw, dc, dw;
        ok0 = recovery_breakdown(stripe_id, f0, dr, nw, dc, dw);
        if (ok0)
          t0.set_from(dr, nw, dc, dw);
      });
      std::thread th1([&]() {
        double dr, nw, dc, dw;
        ok1 = recovery_breakdown(stripe_id, f1, dr, nw, dc, dw);
        if (ok1)
          t1.set_from(dr, nw, dc, dw);
      });
      th0.join();
      th1.join();
      if (!ok0 || !ok1)
        return false;
      total = t0;
      total.absorb_max(t1);
    } else {
      RecoveryBreakdownTimes t0, t1;
      double dr, nw, dc, dw;
      if (!recovery_breakdown(stripe_id, f0, dr, nw, dc, dw))
        return false;
      t0.set_from(dr, nw, dc, dw);
      if (!recovery_breakdown(stripe_id, f1, dr, nw, dc, dw))
        return false;
      t1.set_from(dr, nw, dc, dw);
      total = t0;
      total.absorb_sum(t1);
    }
    break;
  }
  case ECProject::TwoBlockRecoveryMode::GlobalThenSingle: {
    if (!recovery_block_ids.empty()) {
      std::cout << "[Client] warning: recovery_block_ids ignored for "
                   "GlobalThenSingle two-block mode"
                << std::endl;
    }
    const int first = std::min(f0, f1);
    const int second = std::max(f0, f1);
    RecoveryBreakdownTimes global_times;
    if (!call_global_recovery_breakdown(
            stripe_id, {f0, f1}, {first}, global_times.disk_read,
            global_times.network, global_times.decode, global_times.disk_write))
      return false;
    RecoveryBreakdownTimes single_times;
    {
      double dr, nw, dc, dw;
      if (!recovery_breakdown(stripe_id, second, dr, nw, dc, dw))
        return false;
      single_times.set_from(dr, nw, dc, dw);
    }
    total.absorb_sum(global_times);
    total.absorb_sum(single_times);
    break;
  }
  case ECProject::TwoBlockRecoveryMode::LotusSameGroupPlanBased:
    if (!recovery_block_ids.empty()) {
      std::cout << "[Client] warning: recovery_block_ids ignored for Lotus "
                   "same-group two-block mode"
                << std::endl;
    }
    if (!call_global_recovery_breakdown(stripe_id, {f0, f1}, {},
                                        total.disk_read, total.network,
                                        total.decode, total.disk_write))
      return false;
    break;
  default:
    return false;
  }

  disk_read_time = total.disk_read;
  network_time = total.network;
  decode_time = total.decode;
  disk_write_time = total.disk_write;
  return true;
}

namespace {
// Placement group id of a block (node = (stripe_id + group_id) % NodeNum).
// Returns -1 if unknown for this code type (caller then serializes, which is
// safe).
int block_to_placement_group_id(const std::string &code, int k, int r, int z,
                                int bid) {
  try {
    if (code == "AzureLRC")
      return ECProject::get_azurelrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "OptimalLRC")
      return ECProject::get_optimal_lrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "UniformLRC")
      return ECProject::get_uniform_lrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "LotusLRC")
      return ECProject::get_lotuslrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "HLRC")
      return ECProject::get_hlrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "NLRC")
      return ECProject::get_nlrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "ALRC")
      return ECProject::get_alrc_block_id_to_group_id(k, r, z).at(bid);
    if (code == "OLRC")
      return ECProject::get_olrc_block_id_to_group_id(k, r, z).at(bid);
  } catch (const std::exception &) {
    return -1;
  }
  return -1; // e.g. UniLRC: no placement-group map exposed -> serialize
}
} // namespace

std::set<int> Client::recovery_node_set(int stripe_id, int failed_block_id) {
  std::set<int> nodes;
  const std::string &code = m_sys_config->CodeType;
  const int k = m_sys_config->k, r = m_sys_config->r, z = m_sys_config->z;
  const int CN = m_sys_config->NodeNum;
  if (CN <= 0)
    return {}; // unknown -> serialize
  // Dest node (where the failed block lives / is written back).
  int fg = block_to_placement_group_id(code, k, r, z, failed_block_id);
  if (fg < 0)
    return {}; // cannot determine dest node -> serialize (safe)
  nodes.insert(((stripe_id + fg) % CN + CN) % CN);
  // Source nodes: one per placement group in the recovery plan.
  auto plan = ECProject::get_recovery_group_and_block_ids(code, k, r, z,
                                                          failed_block_id);
  for (const auto &p : plan)
    nodes.insert(((stripe_id + p.first) % CN + CN) % CN);
  return nodes;
}

int Client::recovery_dest_node(int stripe_id, int failed_block_id) {
  const std::string &code = m_sys_config->CodeType;
  const int k = m_sys_config->k, r = m_sys_config->r, z = m_sys_config->z;
  const int CN = m_sys_config->NodeNum;
  if (CN <= 0)
    return -1;
  int fg = block_to_placement_group_id(code, k, r, z, failed_block_id);
  if (fg < 0)
    return -1;
  return ((stripe_id + fg) % CN + CN) % CN;
}

bool Client::multi_block_recovery(int stripe_id,
                                  std::vector<int> all_failed_block_ids,
                                  const std::vector<int> &recovery_block_ids) {
  if (all_failed_block_ids.size() != 2) {
    return call_global_recovery(stripe_id, all_failed_block_ids,
                                recovery_block_ids);
  }

  const int f0 = all_failed_block_ids[0];
  const int f1 = all_failed_block_ids[1];
  const std::string &code_type = m_sys_config->CodeType;
  const int k = m_sys_config->k;
  const int r = m_sys_config->r;
  const int z = m_sys_config->z;

  ECProject::TwoBlockRecoveryMode mode =
      ECProject::select_two_block_recovery_mode(code_type, k, r, z, f0, f1);

  switch (mode) {
  case ECProject::TwoBlockRecoveryMode::TwoSingleBlock: {
    // Relaxed Scheme B: the only real concurrency hazard is two recoveries
    // sharing the same DEST proxy, because each proxy receives partials on a
    // single shared, unidentified acceptor (interleaved connections would
    // corrupt both results). Source proxies only connect outbound with per-call
    // buffers, so sharing a read-only source node (e.g. the global-parity rack
    // in OptimalLRC) is safe. => parallel iff the two write-back/dest nodes are
    // distinct (and both determinable). Cannot-determine -> serial.
    int d0 = recovery_dest_node(stripe_id, f0);
    int d1 = recovery_dest_node(stripe_id, f1);
    if (d0 >= 0 && d1 >= 0 && d0 != d1) {
      std::cout
          << "[Client] two-block recovery: different local groups, PARALLEL "
             "(distinct dest nodes "
          << d0 << "," << d1 << "; shared source nodes allowed)" << std::endl;
      bool ok0 = false, ok1 = false;
      std::thread t0([&]() { ok0 = recovery(stripe_id, f0); });
      std::thread t1([&]() { ok1 = recovery(stripe_id, f1); });
      t0.join();
      t1.join();
      return ok0 && ok1;
    }
    std::cout << "[Client] two-block recovery: different local groups, SERIAL "
                 "(same dest node or undeterminable: d0="
              << d0 << ", d1=" << d1 << ")" << std::endl;
    return recovery(stripe_id, f0) && recovery(stripe_id, f1);
  }

  case ECProject::TwoBlockRecoveryMode::GlobalThenSingle: {
    if (!recovery_block_ids.empty()) {
      std::cout << "[Client] warning: recovery_block_ids ignored for "
                   "GlobalThenSingle two-block mode"
                << std::endl;
    }
    const int first = std::min(f0, f1);
    const int second = std::max(f0, f1);
    std::cout << "[Client] two-block recovery: same local group (non-Lotus), "
                 "global block "
              << first << " then single-block " << second << std::endl;
    return call_global_recovery(stripe_id, {f0, f1}, {first}) &&
           recovery(stripe_id, second);
  }

  case ECProject::TwoBlockRecoveryMode::LotusSameGroupPlanBased:
    if (!recovery_block_ids.empty()) {
      std::cout << "[Client] warning: recovery_block_ids ignored for Lotus "
                   "same-group two-block mode"
                << std::endl;
    }
    std::cout << "[Client] two-block recovery: Lotus same local group, "
                 "one-round local recovery "
                 "(2 x BlockSize per helper, no global matrix)"
              << std::endl;
    return call_global_recovery(stripe_id, {f0, f1}, {});
  }
  return false;
}
} // namespace ECProject
