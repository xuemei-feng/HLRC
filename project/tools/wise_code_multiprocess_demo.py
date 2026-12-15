#!/usr/bin/env python3
import argparse, csv, pathlib, signal, socket, subprocess, sys, tempfile, time

def require(x,m):
    if not x: raise RuntimeError(m)
def port():
    s=socket.socket();s.bind(("127.0.0.1",0));p=s.getsockname()[1];s.close();return p
def server_for_node(node):
    return 0 if node == 100 else ((node // 8) + (node % 8)) % 4
def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('dataset',type=pathlib.Path);parser.add_argument('server',type=pathlib.Path);parser.add_argument('coordinator',type=pathlib.Path);parser.add_argument('artifact',type=pathlib.Path)
    parser.add_argument('--server-count',type=int,choices=[4,101],default=101);parser.add_argument('--transport-mode',choices=['direct','pipeline'],default='direct');parser.add_argument('--pipeline-engine',choices=['unary','stream'],default='stream');parser.add_argument('--pipeline-slice-bytes',type=int,default=32768);parser.add_argument('--pipeline-window',type=int,default=8);parser.add_argument('--logical-chunk-bytes',type=int,default=512);parser.add_argument('--chunk-bytes',type=int,default=512);parser.add_argument('--output',default='-');parser.add_argument('--read-bandwidth-kbit',default='0');parser.add_argument('--write-bandwidth-kbit',default='0')
    args=parser.parse_args();dataset,server,coordinator,artifact=args.dataset,args.server,args.coordinator,args.artifact
    chunk=str(args.chunk_bytes)
    with tempfile.TemporaryDirectory() as td:
        root=pathlib.Path(td); server_count=args.server_count; ports=[]
        while len(ports)<server_count:
            candidate=port()
            if candidate not in ports:ports.append(candidate)
        roots=[root/f"server{i}" for i in range(server_count)]
        for r in roots:r.mkdir()
        nodecat=root/"nodes.csv"; rootmap=root/"roots.csv"; placement=root/"placement.csv"
        with nodecat.open('w') as f:
            f.write("node_id,host,port\n")
            for n in range(101):f.write(f"{n},127.0.0.1,{ports[n if server_count==101 else server_for_node(n)]}\n")
        with rootmap.open('w') as f:
            f.write("node_id,storage_root\n")
            for n in range(101):f.write(f"{n},{roots[n if server_count==101 else server_for_node(n)]}\n")
        d=subprocess.run([str(dataset),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-roots',str(rootmap),'--placement',str(placement),'--logical-chunk-bytes',str(args.logical_chunk_bytes),'--chunk-bytes',chunk,'--lost-node','0'],capture_output=True,text=True,timeout=30)
        require(d.returncode==0,d.stderr)
        pristine=placement.read_bytes()
        processes=[]
        try:
            for i in range(server_count):
                nodes=','.join(str(n) for n in range(101) if (n if server_count==101 else server_for_node(n))==i); ready=root/f"ready{i}"
                cmd=[str(server),'--listen-address',f'127.0.0.1:{ports[i]}','--advertise-host','127.0.0.1','--placement',str(placement),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-root',str(roots[i]),'--node-ids',nodes,'--failed-nodes','0','--logical-chunk-bytes',str(args.logical_chunk_bytes),'--chunk-bytes',chunk,'--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--network-egress-bandwidth-kbit',args.read_bandwidth_kbit,'--network-ingress-bandwidth-kbit',args.read_bandwidth_kbit,'--ready-file',str(ready)]
                if (100 if server_count==101 else server_for_node(100))==i:cmd += ['--replacement-node','100']
                else:cmd += ['--replacement-node',str(0xffffffff)]
                processes.append(subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True))
            deadline=time.time()+10
            while time.time()<deadline and not all((root/f'ready{i}').exists() for i in range(server_count)):time.sleep(.05)
            require(all((root/f'ready{i}').exists() for i in range(server_count)),'servers not ready')
            c=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(placement),'--node-catalog',str(nodecat),'--failed-node','0','--replacement-node','100','--logical-chunk-bytes',str(args.logical_chunk_bytes),'--chunk-bytes',chunk,'--transport-mode',args.transport_mode,'--pipeline-engine',args.pipeline_engine,'--pipeline-slice-bytes',str(args.pipeline_slice_bytes),'--pipeline-window',str(args.pipeline_window),'--rpc-workers','16','--compute-kernel','simd','--compute-workers','16','--read-bandwidth-kbit',args.read_bandwidth_kbit,'--write-bandwidth-kbit',args.write_bandwidth_kbit,'--output',args.output],capture_output=True,text=True,timeout=120)
            require(c.returncode==0,c.stderr)
            if args.output == '-': print(c.stdout,end='')
            records=list(csv.DictReader(placement.read_text().splitlines())); lost=next(x for x in records if x['chunk_index']=='0')
            require((lost['node_id'],lost['version'],lost['port'])==('100','2',str(ports[100 if server_count==101 else 0])),'placement commit')
            source=(roots[0]/'node_000/stripe_000000_chunk_000.bin').read_bytes(); replacement=(roots[100 if server_count==101 else 0]/'node_100/stripe_000000_chunk_000.bin.replacement').read_bytes();require(source==replacement,'replacement mismatch')
        finally:
            for p in processes:
                if p.poll() is None:
                    try:os.killpg(p.pid,signal.SIGTERM)
                    except ProcessLookupError:pass
            for p in processes:
                if p.poll() is None:
                    try:p.wait(timeout=5)
                    except subprocess.TimeoutExpired:os.killpg(p.pid,signal.SIGKILL)
    print('WiseCode Phase3A multiprocess demo passed')
if __name__=='__main__':
    import os
    main()
