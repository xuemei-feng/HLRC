## Prototype

The architecture follows master-worker style, like many state-of-art distributed file storage such as HDFS and Ceph. Four major components are client, coordinator, proxy and datanode. 

### Environment Configuration

- Required packages

  * grpc v1.50

  * asio 1.24.0

  * jerasure

- we call them third_party libraries, and the source codes are provided in the `third_party/` directory.

- Before installing these packages, you should install the dependencies of grpc.

  - ```
    sudo apt install -y build-essential autoconf libtool pkg-config
    ```

- Run the following command to install these packages

  - ```
    sh install_third_party.sh
    ```

### System Configuration

- Cluster configuration. The cluster configuration is defined in `clusterInformation.xml`, which contains the following fields:

  * `cluster id`: The unique identifier for each cluster
  * `proxy`: The IP address and port number of the proxy server for this cluster
  * `datanodes`: A list of datanode configurations for this cluster
    - `uri`: The IP address and port number of each datanode

- System parameter configuration. The system parameters are defined in `parameterConfiguration.xml`, which contains the following fields:

  * `AlignedSize`: The size in bytes that data should be aligned to (4096 bytes)
  * `UnitSize`: The basic unit size for data operations (8192 bytes)
  * `BlockSize`: The size of data blocks (16384 bytes)
  * `DatanodeNumPerCluster`: Number of datanodes in each cluster (15)
  * `ClusterNum`: Total number of clusters in the system (12)
  * `CoordinatorIP`: IP address of the coordinator server (0.0.0.0)
  * `CoordinatorPort`: Port number for the coordinator server (55555)
  * `AppendMode`: The mode for append operations, can be:
    - REP_MODE: Replication mode
    - UNILRC_MODE: Uniform LRC mode  
    - CACHED_MODE: Cached mode
  * `alpha`: Parameter for coding (1)
  * `CodeType`: Type of erasure coding scheme, can be:
    - UniLRC: UniLRC
    - AzureLRC: Azure LRC
    - ALRC+: Azure-based variant with `k=96`, `r=3`, and `z=7` (106 blocks per stripe). The seven consecutive data groups have sizes `14,14,14,14,14,13,13`. Each local parity is the XOR of its group, and all globals use the original AzureLRC coefficients across all 96 data blocks.
    - OptimalLRC: Optimal LRC
    - OLRC+: OptimalLRC variant with `k=96`, `r=3`, and `z=7` (106 blocks per stripe). Its seven consecutive data groups have sizes `14,14,14,14,14,13,13`. Each local parity combines the weighted data of its own group with all three global parities; the global parities retain the original OptimalLRC coefficients.
    - UniformLRC: Uniform LRC
    - ULRC+: UniformLRC variant with `k=96`, `r=3`, and `z=7` (106 blocks per stripe). The 96 data blocks followed by 3 global parities form seven groups of sizes `15,14,14,14,14,14,14`. Each local parity combines only its own group members, so the global parities participate only in the last local equation.
  * `k`: Number of data blocks
  * `r`: Number of global parity blocks
  * `z`: Number of local parity blocks

### Compile and Run

- Compile

```
sh compile.sh
```

- Run

```
# Run proxy and datanode
sh start_proxy.sh

# Run coordinator
sh start_coordinator.sh

# Run client
sh test.sh
```

#### Attention

- In `parameterConfiguration.xml`, if `CodeType` is UniLRC, the `k`, `r` is computed based on `alpha` and `z`; if `CodeType` is AzureLRC, ALRC+, OptimalLRC, OLRC+, UniformLRC or ULRC+, the `k`, `r`, and `z` are directly specified.
- start_proxy.sh and start_coordinator.sh scripts need adjustment for different environments.



### Other

#### Directory

- directory `doc/`  is the introduction of system implementation.
- directory `project/` is the system implementation.
- create directory `storage/` to store the data blocks for data nodes.
- create directory `run_cluster_sh/` to store the running shell for each cluster.

#### Tools

- use `small_tools/generator_sh.py` to generate configuration file and running shell for proxy and data node.

