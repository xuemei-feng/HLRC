#!/usr/bin/env python3
import csv, pathlib, signal, socket, subprocess, sys, tempfile, time

def require(x,m):
    if not x: raise RuntimeError(m)
def port():
    s=socket.socket();s.bind(("127.0.0.1",0));p=s.getsockname()[1];s.close();return p
def main():
    dataset,server,coordinator,artifact=map(pathlib.Path,sys.argv[1:5])
    with tempfile.TemporaryDirectory() as td:
        root=pathlib.Path(td); ports=[port() for _ in range(4)]; roots=[root/f"server{i}" for i in range(4)]
        for r in roots:r.mkdir()
        nodecat=root/"nodes.csv"; rootmap=root/"roots.csv"; placement=root/"placement.csv"
        with nodecat.open('w') as f:
            f.write("node_id,host,port\n")
            for n in range(101):f.write(f"{n},127.0.0.1,{ports[n%4]}\n")
        with rootmap.open('w') as f:
            f.write("node_id,storage_root\n")
            for n in range(101):f.write(f"{n},{roots[n%4]}\n")
        d=subprocess.run([str(dataset),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-roots',str(rootmap),'--placement',str(placement),'--chunk-bytes','512','--lost-node','0'],capture_output=True,text=True,timeout=30)
        require(d.returncode==0,d.stderr)
        pristine=placement.read_bytes()
        processes=[]
        try:
            for i in range(4):
                nodes=','.join(str(n) for n in range(101) if n%4==i); ready=root/f"ready{i}"
                cmd=[str(server),'--listen-address',f'127.0.0.1:{ports[i]}','--advertise-host','127.0.0.1','--placement',str(placement),'--storage-root',str(roots[i]),'--node-ids',nodes,'--failed-nodes','0','--chunk-bytes','512','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--ready-file',str(ready)]
                if 100%4==i:cmd += ['--replacement-node','100']
                else:cmd += ['--replacement-node',str(0xffffffff)]
                processes.append(subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True))
            deadline=time.time()+10
            while time.time()<deadline and not all((root/f'ready{i}').exists() for i in range(4)):time.sleep(.05)
            require(all((root/f'ready{i}').exists() for i in range(4)),'servers not ready')
            c=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(placement),'--node-catalog',str(nodecat),'--failed-node','0','--replacement-node','100','--chunk-bytes','512','--rpc-workers','8','--compute-kernel','optimized','--compute-workers','4','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--output','-'],capture_output=True,text=True,timeout=30)
            require(c.returncode==0,c.stderr); row=next(csv.DictReader(c.stdout.splitlines()))
            require(row['process_model']=='multi_process' and int(row['helper_server_processes'])==4 and int(row['distinct_server_endpoints'])==4,'process metrics')
            require(int(row['helper_read_rpc_count'])==99 and int(row['logical_payload_bytes'])==17280,'read metrics')
            require(int(row['write_payload_bytes'])==512 and int(row['audit_verify_bytes'])==512,'write metrics')
            records=list(csv.DictReader(placement.read_text().splitlines())); lost=next(x for x in records if x['chunk_index']=='0')
            require((lost['node_id'],lost['version'],lost['port'])==('100','2',str(ports[0])),'placement commit')
            source=(roots[0]/'node_000/stripe_000000_chunk_000.bin').read_bytes(); replacement=(roots[0]/'node_100/stripe_000000_chunk_000.bin.replacement').read_bytes();require(source==replacement,'replacement mismatch')
            # Fresh metadata must remain byte-identical if a healthy helper server is unavailable.
            failure=root/'failure.csv'; failure.write_bytes(pristine); before=failure.read_bytes(); processes[1].terminate();processes[1].wait(timeout=5)
            bad=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(failure),'--node-catalog',str(nodecat),'--chunk-bytes','512','--rpc-workers','8','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0'],capture_output=True,text=True,timeout=30)
            require(bad.returncode!=0,'failure run succeeded');require(failure.read_bytes()==before,'failure changed placement')
            replacement_path=roots[0]/'node_100/stripe_000000_chunk_000.bin.replacement'
            require(not replacement_path.exists() and not pathlib.Path(str(replacement_path)+'.attempt').exists(),'failed attempt left replacement provenance')
            # A healthy source directory replaced by a symlink must be rejected without metadata commit.
            processes[1]=subprocess.Popen([str(server),'--listen-address',f'127.0.0.1:{ports[1]}','--advertise-host','127.0.0.1','--placement',str(failure),'--storage-root',str(roots[1]),'--node-ids',','.join(str(n) for n in range(101) if n%4==1),'--failed-nodes','0','--replacement-node',str(0xffffffff),'--chunk-bytes','512','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True)
            time.sleep(.3)
            source_dir=roots[1]/'node_001'; outside=root/'outside_node_001'; source_dir.rename(outside);source_dir.symlink_to(outside,target_is_directory=True)
            before=failure.read_bytes()
            escaped=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(failure),'--node-catalog',str(nodecat),'--chunk-bytes','512','--rpc-workers','8','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0'],capture_output=True,text=True,timeout=30)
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
