# 筑寻 · 乡土建筑多模态检索与智能知识服务系统

在本地上传一张建筑照片，或按地点和文字检索建筑档案。打开候选结果后，可以查看附近建筑、追溯文献来源，或询问某座建筑的历史和形制。

服务端使用 C++20。Linux 版本通过非阻塞 Socket、epoll 和工作线程处理请求。图像向量由 DINOv2 提取，文字与图像结果通过加权 RRF 合并，SQLite 保存特征缓存和文献索引。默认轻量版直接返回有出处的原文，完整版还可调用 llama.cpp 和 Qwen 生成回答。

## Linux 快速开始

需要 CMake 3.20 或更新版本、支持 C++20 的编译器、Python 3 和下列开发库。Ubuntu 或 Debian 可执行以下命令。

~~~sh
sudo apt-get update
sudo apt-get install build-essential cmake python3 libssl-dev libpng-dev libjpeg-dev libexif-dev
~~~

在仓库根目录执行以下命令。仓库包含转换后的视觉权重、照片、SQLite 及 llama.cpp 源码。轻量版构建和运行无需模型服务或 API 密钥。首次构建时，CMake 自动把 11 个权重分片合并成 `models/vits14.f32`，并校验 SHA-256。请为合并文件预留 90 MB 空间。

~~~sh
sh build-linux.sh lite
./build-lite/Guide
~~~

打开 [本地导览](http://127.0.0.1:18761/)，点击“试用示例图”，找到惠吉门，询问“惠吉门是什么建筑风格？”并检查文献。再问“惠吉门今天的门票多少钱？”，现有文献无法核实票价，系统应说明这一限制。

- 首次启动会计算图库特征，项目目录须可写。进程默认只监听本机，使用 Ctrl+C 停止。更换端口可执行 `./build-lite/Guide --port 18762`。
- Linux 虚拟机可通过 SSH 转发同一端口，浏览器使用 `127.0.0.1` 和对应端口访问。服务器校验 Host 与 Origin。服务供本机演示，未配置公网 TLS。
- 内存不足时可执行 `JOBS=1 sh build-linux.sh lite`。如需跨机器构建，可设 `AVX2=OFF`。Alpine Linux 构建可用 `apk add build-base linux-headers cmake python3 openssl-dev libpng-dev libjpeg-turbo-dev libexif-dev`。

## 可选的本地生成模型

~~~sh
python3 tools/fetch_qwen.py
sh build-linux.sh full
./build/Guide
~~~

下载脚本从 Hugging Face 获取约 491 MB 的 Qwen2.5-0.5B-Instruct Q4_K_M 并校验 SHA-256。也可以把[指定版本](THIRD_PARTY.md)手动保存到 `models/qwen.gguf` 后运行脚本校验。生成结果需满足证据约束，问答接口会区分 `rag`、`evidence` 和 `refused` 三种结果。

## Windows 轻量版

需要支持 AVX2 的 x64 CPU、Visual Studio C++ 桌面开发工具、CMake 和 Ninja。打开 x64 开发者命令提示符，在仓库根目录执行以下命令。

~~~bat
build.cmd
.\build\Guide.exe
~~~

脚本也支持 `build.cmd "Visual Studio 安装目录"`。Windows 版使用独立的网络和图像解码实现，下面的 Reactor 验收脚本仅适用于 Linux。

## 验证运行结果

构建脚本会运行地理、视觉标签、图库回查三组 CTest。Linux 上还可执行以下验收，脚本自行选择空闲端口、启动程序并检查正常停机。

~~~sh
sh verify-linux.sh build-lite/Guide
# 如已构建完整版，可另测
sh verify-linux.sh build/Guide
~~~

结果写入 `runs/`。测试需访问本进程的 Linux `/proc`，如文件描述符上限太小可在测试前运行 `ulimit -n 4096`。检查范围包括分段上传、地理筛选、问答出处、损坏图片、超时与连接回收。静态文件测试在有无 256 个空闲连接两种情况下各发起 512 次请求，校验响应内容。该数据不衡量并发推理能力。

图库包含 4 张有署名的照片。部分档案仅有文字和位置资料。使用图库原图回查可验证流程和排序，无法据此估算新拍照片的识别准确率。照片可能含有 GPS 信息，上传和检索均在本地完成。

## 代码与资料

| 功能 | 入口 |
| --- | --- |
| Reactor、队列、连接超时和写回 | [server_linux.cpp](src/server_linux.cpp) · [http_linux.hpp](src/http_linux.hpp) |
| 向量检索、文字索引和 SQLite 缓存 | [engine.cpp](src/engine.cpp) · [vision.cpp](src/vision.cpp) |
| 导览推荐、问答和本地推理 | [guide.cpp](src/guide.cpp) · [llm.cpp](src/llm.cpp) |
| 组件、模型、照片与文献来源 | [第三方清单](THIRD_PARTY.md) · [照片署名](data/photos/ATTRIBUTION.md) · [导览文献](data/knowledge.md) · [档案说明](data/SOURCES.md) |
