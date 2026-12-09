#!/usr/bin/env python3
import argparse, csv, pathlib, signal, socket, subprocess, sys, tempfile, time

def require(x,m):
    if not x: raise RuntimeError(m)
def port():
    s=socket.socket();s.bind(("127.0.0.1",0));p=s.getsockname()[1];s.close();return p
def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('dataset',type=pathlib.Path);parser.add_argument('server',type=pathlib.Path);parser.add_argument('coordinator',type=pathlib.Path);parser.add_argument('artifact',type=pathlib.Path)
    parser.add_argument('--chunk-bytes',type=int,default=512);parser.add_argument('--output',default='-');parser.add_argument('--read-bandwidth-kbit',default='0');parser.add_argument('--write-bandwidth-kbit',default='0')
    args=parser.parse_args();dataset,server,coordinator,artifact=args.dataset,args.server,args.coordinator,args.artifact
    chunk=str(args.chunk_bytes)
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
        d=subprocess.run([str(dataset),'--artifact',str(artifact),'--node-catalog',str(nodecat),'--storage-roots',str(rootmap),'--placement',str(placement),'--chunk-bytes',chunk,'--lost-node','0'],capture_output=True,text=True,timeout=30)
        require(d.returncode==0,d.stderr)
        pristine=placement.read_bytes()
        processes=[]
        try:
            for i in range(4):
                nodes=','.join(str(n) for n in range(101) if n%4==i); ready=root/f"ready{i}"
                cmd=[str(server),'--listen-address',f'127.0.0.1:{ports[i]}','--advertise-host','127.0.0.1','--placement',str(placement),'--storage-root',str(roots[i]),'--node-ids',nodes,'--failed-nodes','0','--chunk-bytes',chunk,'--read-bandwidth-kbit','0','--write-bandwidth-kbit','0','--ready-file',str(ready)]
                if 100%4==i:cmd += ['--replacement-node','100']
                else:cmd += ['--replacement-node',str(0xffffffff)]
                processes.append(subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True))
            deadline=time.time()+10
            while time.time()<deadline and not all((root/f'ready{i}').exists() for i in range(4)):time.sleep(.05)
            require(all((root/f'ready{i}').exists() for i in range(4)),'servers not ready')
            c=subprocess.run([str(coordinator),'--artifact',str(artifact),'--placement',str(placement),'--node-catalog',str(nodecat),'--failed-node','0','--replacement-node','100','--chunk-bytes',chunk,'--rpc-workers','16','--compute-kernel','simd','--compute-workers','16','--read-bandwidth-kbit',args.read_bandwidth_kbit,'--write-bandwidth-kbit',args.write_bandwidth_kbit,'--output',args.output],capture_output=True,text=True,timeout=30)
            require(c.returncode==0,c.stderr)
            if args.output == '-': print(c.stdout,end='')
            records=list(csv.DictReader(placement.read_text().splitlines())); lost=next(x for x in records if x['chunk_index']=='0')
            require((lost['node_id'],lost['version'],lost['port'])==('100','2',str(ports[0])),'placement commit')
            source=(roots[0]/'node_000/stripe_000000_chunk_000.bin').read_bytes(); replacement=(roots[0]/'node_100/stripe_000000_chunk_000.bin.replacement').read_bytes();require(source==replacement,'replacement mismatch')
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
