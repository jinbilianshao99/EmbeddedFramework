# 离线源码与校验

这里只保存源码归档，构建时不访问网络。归档路径与 SHA-256 固定于 [Dependencies.cmake](../cmake/Dependencies.cmake)。更新前复核上游公告、许可证和目标机兼容性，替换后重新执行完整验收。归档哈希用于发现内容变化，不替代整包签名。

* liblsx v0.8.5 候选，已交付的源码快照 `2f904e61027e9409acc1ff086ac24e22cac66568`，非上游正式发布。SHA-256 `887c4f033aebf9582dd7b0b6ac9344556b6d4f7adba507ac833acc338b3b321e`。LICENSE 和第三方声明保留在归档内。使用单库静态目标、Timer 和 Crypto，以及其中的 nlohmann/json 头文件；不使用头文件目录下附带的 SQLite 分平台头，也不启用旧配置服务器。
* [SQLite 3.48.0 官方 amalgamation](https://www.sqlite.org/2025/sqlite-amalgamation-3480000.zip)，ZIP SHA-256 `d9a15a42db7c78f88fe3d3c5945acce2f4bfe9e4da9f685cd19f6ea1d40aa884`。已对照[官方发布记录](https://sqlite.org/releaselog/3_48_0.html)核对 sqlite3.c 的 SHA3-256 为 `522bd9492526147d12fc8521028eb960557353d8f08c2035f15ac737d4b91e21`，源码 ID 为 `d2fe6b05f38d9d7cd78c5d252e99ac59f1aea071d669830c1ffe4e8966e84010`。sqlite3.h 与 liblsx 中同版头文件字节一致。使用归档里的 sqlite3.c 和匹配的 sqlite3.h，不编译 shell。可通过指定 `-DEMBFW_SYSTEM_SQLITE=ON` 改用板卡 SDK 的开发包。此版固定供离线示例复现实验，生产选型需复查修订、备份和介质策略。
* Web 组合还用目标平台的 OpenSSL 3 开发包，不在本目录提供其源码或二进制。无 Web 不要求 OpenSSL。目标 C/C++ 运行库、线程和系统基础组件由板卡 SDK 提供。
