# 原生注入器

默认模式通过 CBT Hook 加载 Runtime，并按 `d3dx.ini` 的 `inject_dlls` 顺序处理附加 DLL。`--preload-runtime` 在挂起目标中先加载 SSMT Runtime，再加载附加 DLL 和可选 PluginHost，最后恢复目标主线程；这用于需要在图形初始化前建立完整链路的热注入场景，不向游戏目录放置代理 DLL。

D3D11 预加载会先加载系统目录的 D3D11，再加载 SSMT Runtime，确保后者在初始化时能挂钩真实系统入口。否则 Unity 稍后加载系统库时可能绕开 Runtime。最终检测比较完整文件身份，不能把系统同名 DLL 当作 Runtime。`InjectorRuntimeGraphics` 使用真实 Runtime、延迟加载系统库的目标及 WARP Context 身份检查；可给脚本传入 `-ReShadePath` 检查同一 Host 共存。它仍不能代替游戏内 Mod / NR 验收。

`InjectorUnitySwapChain` 另外覆盖 BGRA 设备、Device1 / Context1、分开创建交换链以及 `GetDevice` 取回设备。夹具通过取回的 Context 清屏，再回读像素，确认 INI 的替换命令确实执行；只检查模块存在或 Present 不足以证明 Mod 路径有效。PowerShell 先在恢复屏障处持有目标进程句柄，再检查退出码和完成标记，避免目标提前退出被误报通过。注入用例通过 CTest 资源锁串行运行。

图形脚本默认显式选择 WARP，不继承外层的硬件测试环境。只有手动传入 `-Hardware` 才使用显卡；真实 ReShade 对 WARP 会跳过部分代理，因此 WARP 共存不能替代硬件验收。硬件测试若伴随 `nvlddmkm 153` 或其他驱动异常，应保留当次时间和日志并停止重复运行，不能将超时一概归因于联网检查，也不能据此断言已经定位到指针冲突。

`--set-env NAME=VALUE`、`--unset-env NAME` 可以重复使用。环境在提权后的 Run.exe 内设置，由本次创建的游戏继承，不修改 SSMT、系统或用户的环境；不能与外部目标的 `--inject-mode direct` 一起使用。Hosted ReShade 应显式传入其 DLL、配置路径及图形 Hook 开关，避免依赖 ShellExecute 跨提权继承环境。

终末地使用 `--inject-mode direct --wait-for-target --process-timeout 120`，目标由官方启动器创建。目标匹配完整 EXE 文件身份，Runtime 检测也匹配实际 DLL 文件身份；系统同名 DLL 不视为成功。失败不会结束外部创建的游戏。

外部启动器等待本次 Run.exe 的 `loader_ready` 事件。CBT 等待模式在 Hook 安装且本地 Runtime 加载成功后报告；直接等待模式在目标路径与注入库预检通过、开始等待目标时报告。`launch_started` 在单实例检查前发出，进程名出现或该事件均不能代替就绪。`loader_already_running` 等预检错误不得报告就绪，也不能继续外部启动器；就绪仍不代表游戏已注入，最终状态继续以 `launch_complete` / `launch_error` 为准。

以独立目录配置 `SSMT_INJECTOR_REQUIRE_ADMIN=OFF`、`SSMT_INJECTOR_BUILD_TESTS=ON` 后，构建夹具并执行 CTest。测试覆盖真实进程注入、额外 DLL 顺序、PluginHost、同名进程/DLL、失败处理和预加载目标的环境继承与删除。正式目标保留管理员 manifest。夹具通过不代表真实游戏的反作弊、图形或 NR 已验收。
测试构建使用独立的固定单实例互斥量，避免与正在等待的真实 Loader 冲突；夹具之间仍需串行执行。就绪回归覆盖目标启动前的真实事件及重复 Loader 拒绝，不能只在 `--test-mode` 中伪造事件。
