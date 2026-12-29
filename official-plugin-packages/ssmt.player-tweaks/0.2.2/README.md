# Player Tweaks 0.2.2 正式包

这是 Native Release 使用的 Player Tweaks 正式插件包，要求 Plugin API 1.2。包内后台提供统一配置页的读取、保存和 schema 方法，原神运行时 DLL 提供已验证的相机缩放与配队流程修正，崩铁使用设置后台而不注入该 DLL。

本版本包含 2026 年 12 月游戏布局的安全校验，配队加速只在原生倒计时继续帧生效，相机距离更新覆盖新增的最终写回点。无法验证布局时保持游戏原行为。

正式工作流先构建 `tools/build-plugin-backends.ps1 -Backends player-tweaks` 和 Native DLL，再按 `build-artifacts.json` 组装包。后台与 DLL 均由打包器按实际字节写入 SHA-256，`release-status.json` 和 `build-artifacts.json` 不会进入可安装包。

打包成功只证明清单、构建产物和包内哈希通过校验，不替代用户在目标游戏版本中的长期稳定性复测。
