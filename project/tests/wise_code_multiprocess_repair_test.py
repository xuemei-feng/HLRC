#!/usr/bin/env python3
import csv, pathlib, signal, socket, subprocess, sys, tempfile, time

def require(x,m):
    if not x: raise RuntimeError(m)
def port():
    s=socket.socket();s.bind(("127.0.0.1",0));p=s.getsockname()[1];s.close();return p
def server_for_node(node):
    return 0 if node == 100 else ((node // 8) + (node % 8)) % 4
def main():
    dataset,server,coordinator,artifact=map(pathlib.Path,sys.argv[1:5])
    with tempfile.TemporaryDirectory() as td:
        root=pathlib.Path(td); ports=[port() for _ in range(4)]; roots=[root/f"server{i}" for i in range(4)]
        for r in roots:r.mkdir()
        nodecat=root/"nodes.csv"; rootmap=root/"roots.csv"; placement=root/"placement.csv"
        with nodecat.open('w') as f:
            f.write("node_id,host,port\n")
            for n in range(101):f.write(f"{n},127.0.0.1,{ports[server_for_node(n)]}\n")
        with rootmap.open('w') as f:
            f.write("node_id,storage_root\n")
            for n in range(101):f.write(f"{n},{roots[server_for_node(n)]}\n")
        d=subprocess.run([str(dataset),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-roots',str(rootmap),'--placement',str(placement),'--logical-chunk-bytes','4096','--chunk-bytes','4096','--lost-node','0'],capture_output=True,text=True,timeout=30)
        require(d.returncode==0,d.stderr)
        pristine=placement.read_bytes()
        processes=[]
        try:
            for i in range(4):
                nodes=','.join(str(n) for n in range(101) if server_for_node(n)==i); ready=root/f"ready{i}"
                cmd=[str(server),'--listen-address',f'127.0.0.1:{ports[i]}','--advertise-host','127.0.0.1','--placement',str(placement),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-root',str(roots[i]),'--node-ids',nodes,'--failed-nodes','0','--logical-chunk-bytes','4096','--chunk-bytes','4096','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--network-egress-bandwidth-kbit','0','--network-ingress-bandwidth-kbit','0','--ready-file',str(ready)]
                if server_for_node(100)==i:cmd += ['--replacement-node','100']
                else:cmd += ['--replacement-node',str(0xffffffff)]
                processes.append(subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True))
            deadline=time.time()+10
            while time.time()<deadline and not all((root/f'ready{i}').exists() for i in range(4)):time.sleep(.05)
            require(all((root/f'ready{i}').exists() for i in range(4)),'servers not ready')
            c=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(placement),'--node-catalog',str(nodecat),'--failed-node','0','--replacement-node','100','--logical-chunk-bytes','4096','--chunk-bytes','4096','--rpc-workers','8','--compute-kernel','optimized','--compute-workers','4','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--output','-'],capture_output=True,text=True,timeout=30)
            require(c.returncode==0,c.stderr); row=next(csv.DictReader(c.stdout.splitlines()))
            require(row['process_model']=='multi_process' and int(row['helper_server_processes'])==101 and int(row['distinct_server_endpoints'])==101,'process metrics')
            require(int(row['helper_read_rpc_count'])==99 and int(row['logical_payload_bytes'])==138240,'read metrics')
            require(int(row['write_payload_bytes'])==4096 and int(row['audit_verify_bytes'])==4096,'write metrics')
            records=list(csv.DictReader(placement.read_text().splitlines())); lost=next(x for x in records if x['chunk_index']=='0')
            require((lost['node_id'],lost['version'],lost['port'])==('100','2',str(ports[0])),'placement commit')
            source=(roots[0]/'node_000/stripe_000000_chunk_000.bin').read_bytes(); replacement=(roots[0]/'node_100/stripe_000000_chunk_000.bin.replacement').read_bytes();require(source==replacement,'replacement mismatch')
            # Recreate pristine placement and exercise RP with one 32-byte subchunk wave.
            placement.write_bytes(pristine)
            pipeline=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(placement),'--node-catalog',str(nodecat),'--failed-node','0','--replacement-node','100','--logical-chunk-bytes','4096','--chunk-bytes','4096','--transport-mode','pipeline','--pipeline-engine','unary','--pipeline-slice-bytes','32','--pipeline-window','4','--pipeline-repeat-first-wave','true','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--output','-'],capture_output=True,text=True,timeout=60)
            require(pipeline.returncode==0,pipeline.stderr); prow=next(csv.DictReader(pipeline.stdout.splitlines()))
            require(prow['transport_mode']=='pipeline' and int(prow['pipeline_wave_count'])==8,'pipeline metrics')
            require(int(prow['sibling_relay_count'])==12 and int(prow['sibling_relay_endpoint_count'])==4,'pipeline relay topology')
            require(int(prow['pipeline_storage_read_bytes'])==138240,'pipeline storage reads')
            sibling_endpoints=[server_for_node(chunk) for chunk in range(8,97,8)]
            route_endpoints=sibling_endpoints+[server_for_node(100)]
            cross_endpoint_forwards=sum(a != b for a,b in zip(route_endpoints,route_endpoints[1:]))
            accumulator_bytes=16*32*8
            remote_bytes=int(prow['pipeline_remote_helper_bytes'])
            network_bytes=int(prow['pipeline_network_payload_bytes'])
            require(cross_endpoint_forwards==11,'unexpected fixed RP route topology')
            require(network_bytes==remote_bytes+cross_endpoint_forwards*accumulator_bytes,'pipeline network accounting')
            require(network_bytes>remote_bytes,'pipeline did not exercise cross-process relay')
            require(int(prow['coordinator_repair_data_plane_bytes'])==0 and int(prow['pipeline_duplicate_waves'])==1,'pipeline data plane/idempotency')
            require(int(prow['pipeline_window_requested'])==4 and int(prow['pipeline_peak_inflight_waves'])>1,'coordinator pipeline concurrency')
            require(int(prow['pipeline_peak_server_active_waves'])>1,'server pipeline concurrency')
            require(prow['bandwidth_model']=='per_node_full_duplex_ingress_egress','pipeline bandwidth model')
            replacement=(roots[0]/'node_100/stripe_000000_chunk_000.bin.replacement').read_bytes();require(source==replacement,'pipeline replacement mismatch')
            # Fresh metadata must remain byte-identical if a healthy helper server is unavailable.
            failure=root/'failure.csv'; failure.write_bytes(pristine); before=failure.read_bytes(); processes[1].terminate();processes[1].wait(timeout=5)
            bad=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(failure),'--node-catalog',str(nodecat),'--logical-chunk-bytes','4096','--chunk-bytes','4096','--rpc-workers','8','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0'],capture_output=True,text=True,timeout=30)
            require(bad.returncode!=0,'failure run succeeded');require(failure.read_bytes()==before,'failure changed placement')
            replacement_path=roots[0]/'node_100/stripe_000000_chunk_000.bin.replacement'
            require(not replacement_path.exists() and not pathlib.Path(str(replacement_path)+'.attempt').exists(),'failed attempt left replacement provenance')
            # A healthy source directory replaced by a symlink must be rejected without metadata commit.
            processes[1]=subprocess.Popen([str(server),'--listen-address',f'127.0.0.1:{ports[1]}','--advertise-host','127.0.0.1','--placement',str(failure),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-root',str(roots[1]),'--node-ids',','.join(str(n) for n in range(101) if server_for_node(n)==1),'--failed-nodes','0','--replacement-node',str(0xffffffff),'--logical-chunk-bytes','4096','--chunk-bytes','4096','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--network-egress-bandwidth-kbit','0','--network-ingress-bandwidth-kbit','0'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True)
            time.sleep(.3)
            source_dir=roots[1]/'node_001'; outside=root/'outside_node_001'; source_dir.rename(outside);source_dir.symlink_to(outside,target_is_directory=True)
            before=failure.read_bytes()
            escaped=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(failure),'--node-catalog',str(nodecat),'--logical-chunk-bytes','4096','--chunk-bytes','4096','--rpc-workers','8','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0'],capture_output=True,text=True,timeout=30)
            require(escaped.returncode!=0,'symlink escape succeeded');require(failure.read_bytes()==before,'symlink escape changed placement')
            require(not replacement_path.exists() and not pathlib.Path(str(replacement_path)+'.attempt').exists(),'symlink failure left replacement provenance')
            source_dir.unlink();outside.rename(source_dir)
        finally:
            for p in processes:
                if p.poll() is None:
                    try:os.killpg(p.pid,signal.SIGTERM)
                    except ProcessLookupError:pass
            for p in processes:
                if p.poll() is None:
                    try:p.wait(timeout=5)
                    except subprocess.TimeoutExpired:os.killpg(p.pid,signal.SIGKILL)
    print('WiseCode multiprocess repair test passed')
if __name__=='__main__':
    import os
    main()
