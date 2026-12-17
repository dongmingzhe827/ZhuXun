# 第三方代码、模型和数据

本项目在本机使用并保留上游版权及许可。不同部分的授权范围独立。

| 组件 | 版本与来源 | 本地文件与用途 |
|---|---|---|
| Tabler | [模板源码](https://github.com/tabler/tabler/tree/ddd31272c3501a27260d0a11f9f008f18adba59e) 与 [@tabler/core 1.4.0](https://www.npmjs.com/package/@tabler/core/v/1.4.0) | MIT。vendor/tabler 放置原版相册、卡片及搜索模板，web/vendor 下为预编译的 CSS 和 JS，包含原有版权声明。应用将模板的 Astro 循环改为本地 API 渲染，保留卡片、网格和侧栏布局，增加相机、定位、知识问答和推荐交互。|
| Tabler Icons | [3.34.1](https://www.npmjs.com/package/@tabler/icons/v/3.34.1) | MIT。web/vendor/outline 包含使用的 SVG，许可见 web/vendor/LICENSE。 |
| DINOv2 ViT-S/14 | [Meta DINOv2](https://github.com/facebookresearch/dinov2) | Apache 2.0。使用预训练模型，变换权重布局，未微调。见 models/NOTICE.txt 与 Apache-2.0.txt。 |
| Qwen2.5-0.5B-Instruct Q4_K_M | [Qwen 官方 GGUF 原件](https://huggingface.co/Qwen/Qwen2.5-0.5B-Instruct-GGUF/tree/9217f5db79a29953eb74d5343926648285ec7e67) | Apache 2.0。Qwen Team。文件名改为 qwen.gguf，未改变模型参数。SHA-256 为 74a4da8c9fdbcd15bd1f6d01d621410d31c6fc00986f5eb687824e7b93d7a9db。|
| llama.cpp | [b6347](https://github.com/ggml-org/llama.cpp/tree/078ce23ea77988f2fe1a42afb18d58bc084d55fa) | MIT。CPU 推理所需 CMake、头文件、ggml、src 与许可证保存在 vendor/llama.cpp。|
| JSON for Modern C++ | [v3.12.0](https://github.com/nlohmann/json/tree/v3.12.0) | MIT。vendor/nlohmann 跟随 llama.cpp 上游单头文件，保留许可。 |
| SQLite | [SQLite](https://sqlite.org/) | 公有领域，启用 FTS5。源码信息见 vendor/README.txt。 |
| 坐标与文献 | © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright) 等 | 公开资料摘要及逐条来源见 data/knowledge.md、knowledge.json。地图数据按 ODbL 1.0。 |
| 演示图片 | [Wikimedia Commons 照片清单](data/photos/ATTRIBUTION.md) | 4 张原图分别按 CC BY 或 CC BY-SA 许可署名使用。转发时请保留署名和各自的许可。 |
