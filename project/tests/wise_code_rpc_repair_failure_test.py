#!/usr/bin/env python3
import pathlib, re, subprocess, sys, tempfile, time

def require(value, message):
    if not value: raise RuntimeError(message)
def run(exe, artifact, root, extra):
    return subprocess.run([str(exe),'--artifact',str(artifact),'--work-dir',str(root),'--chunk-bytes','512','--lost','0','--warmup','0','--iterations','1','--rpc-workers','4','--keep-files','--output','-','--read-bandwidth-kbit','0','--write-bandwidth-kbit','0',*extra],text=True,capture_output=True,timeout=10)
def run_dir(completed):
    match=re.search(r'Failure preserved run directory for investigation: (.+)',completed.stderr)
    require(match,'missing preserved run directory')
    return pathlib.Path(match.group(1).strip())
def main():
    exe, artifact=map(pathlib.Path,sys.argv[1:3])
    with tempfile.TemporaryDirectory() as directory:
        root=pathlib.Path(directory)
        immediate=run(exe,artifact,root,['--inject-read-failure-node','1'])
        require(immediate.returncode!=0,'injected failure succeeded')
        require(not (run_dir(immediate)/'node_000/stripe_000000_chunk_000.bin.rpc_replacement').exists(),'stale replacement survived failure')
        begin=time.monotonic()
        timeout=run(exe,artifact,root,['--inject-read-delay-node','1','--inject-read-delay-ms','300','--rpc-deadline-ms','100'])
        require(timeout.returncode!=0,'deadline injection succeeded')
        require(time.monotonic()-begin<5,'deadline test took too long')
        require(not (run_dir(timeout)/'node_000/stripe_000000_chunk_000.bin.rpc_replacement').exists(),'timeout wrote replacement')
    print('WiseCode RPC repair failure safety test passed')
if __name__=='__main__': main()
