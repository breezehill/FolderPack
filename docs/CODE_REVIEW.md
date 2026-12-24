# FolderPack 发版前代码走查与评审

- 日期：2026-12-22（2026-12-23 修订：清单落地、补充测试补入 `tests/extra.sh`、出包时补 R-10；2026-12-24 追加 R-11：三档架构）
- 范围：`src/` 全部 7 个实现文件 + 8 个头文件，`build.sh`，`tests/regress.sh`、`tests/extra.sh`
- 工具链：w64devkit g++ 13（`-std=c++17 -O2 -DNDEBUG`）+ 同目录的 `i686-w64-mingw32-*`（32 位 stub），严格警告全量编译 + 手工走查 + 回归脚本

## 1. 结论

**可以发版。没有阻塞项。**

- 归档格式 FPK1 v4 未发现问题：字段语义、边界校验链、CRC 分层、签名包定位、原子替换都成立；v4 相对 v3 只多两样（`ConfigHead` 28 B 里的 `run64_len`、`flags` 中的两位架构），旧的 v3 包按版本号直接拒收，不做跨版本兼容。
- 严格警告编译全量通过，R-6 修掉之后**零告警**。
- `./tests/regress.sh` 四步全绿（打包产物、签名包追加证书表后逐字节一致、解包校验通过）。
- `./tests/extra.sh` 四组补充检查全绿（损坏包三种改法、ANSI 存盘设置文件、无可压缩余量目录、三档架构与两条错配拦截）。
- 发布二进制无构建机路径：`FolderPack.exe`、`stub.exe`、`stub32.exe` 及三个成品包扫描 `SysBackup` / `w64devkit` / `Users.<用户名>` / `AIworkbuddy` 全部零命中（R-10）。
- 三档架构在真机上各跑过一次：双架构包在 64 位系统上正确拉起 64 位启动程序，仅 32 位包在 WOW64 下解包后内容与源逐字节一致（R-11）。

清单里的 9 项**已于 2026-12-23 全部落地**（见 3.10），出包前补了第 10 项，之后又追加第 11 项（三档架构），每次改完都重跑构建与回归，全绿。

**版本 1.1.0（2026-12-24）**：只改 `src/version.h` 的 6 个宏与 `src/app.manifest` 的 `assemblyIdentity@version`，逻辑、归档格式、打包与解压路径均未触碰，故本轮只重编并核对版本资源（`FileVersion`/`ProductVersion` = 1.1.0.0、页眉胶囊 `v1.1`、关于卡片 `1.1.0.0`），**未重跑两套回归**——`tests/` 里没有任何一处断言 FolderPack 自身的版本号（唯一的 VERSIONINFO 断言针对样例程序的 `2,5,1,0`），升版不可能改变任何一条检查的结果。

## 2. 覆盖度

逐行通读：

| 文件 | 内容 |
| --- | --- |
| `src/format.h` | 全部 148 行，格式契约 |
| `src/common.cpp` / `.h` | 全部，文本与路径工具层 |
| `src/preset.cpp` | 全部，设置与方案读写 |
| `src/ui_util.cpp` / `.h` | 全部，GDI+ 与外壳封装 |
| `src/combo_menu.cpp` | 全部，下拉面板 |
| `build.sh` | 全部，编译与链接参数 |
| `src/pack_core.cpp` | 除 320–740（探测与小工具）外全部 |
| `src/sfx.cpp` | 1–1446（格式校验 + 提取主循环）＋提取后处理、快捷方式、启动子进程、对话框片段 |
| `src/builder.cpp` | 对话框范式（1464–2033）、投放目标与线程（2200–2560）、窗口消息与启动（3560–3716）、文件对话框与剪贴板 |

抽样（未逐行）：`builder.cpp` 的布局与绘制（约 1800 行）、`sfx.cpp` 1446–3015 的 SFX 窗口绘制。这两块是纯绘制代码，风险集中在坐标与颜色，已由多轮目检覆盖；本轮按模块边界抽样，未发现资源生命周期问题。

## 3. 问题清单

| 编号 | 级别 | 位置 | 一句话 |
| --- | --- | --- | --- |
| R-1 | 应修 | `common.cpp:13-20` | `Utf8ToWide` 两次转换的严格模式不一致，`ok == nullptr` 且输入非 UTF-8 时返回一串 NUL |
| R-2 | 应修 | `builder.cpp:3600-3613` | 确认框期间打包恰好结束，点「退出」窗口不关 |
| R-3 | 建议 | `combo_menu.cpp:354` 等 5 处 | 嵌套模态循环吞掉 `WM_QUIT`，未重新投递 |
| R-4 | 建议 | `pack_core.cpp:1321` | 固实流里源文件打不开被报成「写入失败」 |
| R-5 | 建议 | `pack_core.cpp:1209-1211` | PE 头自检失败时错误文案取自陈旧的 `GetLastError()` |
| R-6 | 建议 | `pack_core.cpp:1430` | 唯一编译告警，两个分支等价，可并成一行 |
| R-7 | 建议 | `preset.cpp:53-84` | 写盘临时名固定、读写都不走 `MakeLongPath` |
| R-8 | 建议 | `sfx.cpp:359-375` | `IsValidRelPath` 不拒设备名（`CON` / `NUL` / `COM1`） |
| R-9 | 清理 | `ui_util.cpp:133-135` | 悬空注释，描述的「ember bar」已经不存在 |
| R-10 | 应修 | `build.sh:18-24` | 没开 `-DNDEBUG`，miniz 的 `assert()` 把构建机绝对路径写进了发布二进制 |
| R-11 | 应修 | `pack_core.cpp` / `sfx.cpp` / `src/app.manifest` | 三档架构落地：stub 位数错配必须在打包期报错、清单必须中性架构、WOW64 两个坑；顺带修 `preset.cpp` 的 `tab` 钳制漂移 |

### R-1（应修）`Utf8ToWide` 的严格/宽松不一致

```cpp
int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ...);   // 第一遍：严格
if (n <= 0) {
    if (ok) *ok = false;
    n = MultiByteToWideChar(CP_UTF8, 0, ...);                      // 第二遍：宽松
    if (n <= 0) return std::wstring();
}
std::wstring out((size_t)n, L'\0');
MultiByteToWideChar(CP_UTF8, ok && !*ok ? 0 : MB_ERR_INVALID_CHARS, ..., &out[0], n);
```

第二遍转换的模式由 `ok && !*ok` 决定。调用方传 `ok == nullptr` 时这个表达式恒为假，于是**第二遍仍然用严格模式**，而它刚刚在同样的字节上失败过，返回 0，`out` 就留成 n 个 `L'\0'`，函数把它当正常结果返回。

受影响的实际调用点只有一个，但正好是关键路径：`preset.cpp:109` 的 `SplitLines`。用户拿记事本/旧编辑器把 `settings.ini` 或 `presets.ini` 存成 ANSI（GBK）后，整个文件被读成一串 NUL，`find(L'=')` 全部失败，**全部设置或全部方案被静默丢弃**，界面回到默认状态，用户看不到任何提示。

建议补丁（顺带把返回值校验补上）：

```cpp
std::wstring Utf8ToWide(const std::string& s, bool* ok) {
    if (ok) *ok = true;
    if (s.empty()) return std::wstring();
    // The strict pass runs first because it is the only one that can tell the caller the bytes
    // were not UTF-8. The second pass has to repeat whichever mode the first one settled on:
    // with ok == nullptr there is nothing to remember the verdict, and asking for strict again
    // would fail on the very bytes that were just accepted, leaving a string of NUL characters.
    bool lenient = false;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) {
        lenient = true;
        if (ok) *ok = false;
        n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
        if (n <= 0) return std::wstring();
    }
    std::wstring out((size_t)n, L'\0');
    const int got = MultiByteToWideChar(CP_UTF8, lenient ? 0 : MB_ERR_INVALID_CHARS, s.data(),
                                        (int)s.size(), &out[0], n);
    if (got <= 0) return std::wstring();
    out.resize((size_t)got);
    return out;
}
```

复现方法：把 `%USERPROFILE%\Documents\CeriSystemPlatform\FolderPack\settings.ini` 用记事本另存为 ANSI，重启 FolderPack，界面配置应全部丢失（改后应保持）。

### R-2（应修）确认框与 `WM_APP_DONE` 的竞态

`WM_CLOSE`（`builder.cpp:3600`）在 `State::Building` 时弹确认框，确认框是带嵌套消息循环的模态窗口。这个循环会分发**本线程全部**消息，包括打包线程投递给主窗口的 `WM_APP_DONE`。于是：

1. 用户点 ×，确认框弹出；
2. 打包恰好在此刻结束，`WM_APP_DONE` 在嵌套循环里被分发，`FinishBuild` 把状态改成 `Done` 并关掉线程（`builder.cpp:2342` 置 `app.thread = nullptr`）；
3. 用户选「退出」，`ConfirmBox` 返回真；
4. 代码回到 `WM_CLOSE`，此时它依据的是**弹框之前**的判断，仍然执行 `closeWhenDone = true; cancel.store(true);` 并返回；
5. 线程已经结束，不会再有 `WM_APP_DONE`，窗口停在原地。用户得再点一次 × 才关得掉（第二次走到 `SaveStateNow` + `DestroyWindow`）。

窗口最终能关，不丢数据，但「点了退出没反应」是用户能感知到的异常。建议在弹框之后重判一次：

```cpp
            if (!ConfirmBox(*app, T(L"打包尚未完成", L"Building in progress"), ...))
                return 0;
            // The modal loop above dispatches this thread's messages, so the build may well have
            // finished while the question was on screen. Then there is nothing left to cancel and
            // no WM_APP_DONE will ever arrive: close the window here instead of waiting for one.
            if (app->state != State::Building || !app->thread) {
                SaveStateNow(*app);
                DestroyWindow(hwnd);
                return 0;
            }
            app->closeWhenDone = true;
```

### R-3（建议）嵌套模态循环吞掉 `WM_QUIT`

同样的嵌套循环出现在 5 处：`combo_menu.cpp:354`、`builder.cpp:1712`（保存方案框）、`builder.cpp:2018`（消息框）、`sfx.cpp:1827`（确认框）、`sfx.cpp:2238`（启动参数框）、`sfx.cpp:3007`（主循环除外）。前 5 处都以 `GetMessageW(...) > 0` 或 `got <= 0` 结束循环，`WM_QUIT` 被消费掉之后没有重新投递，外层循环会永远等下去。

现在的触发面很窄（模态框开着时系统才投递 `WM_QUIT`，而任务管理器「结束任务」是发 `WM_CLOSE` 再强杀），所以列为建议。统一改成下面这个形状即可，一次改 5 处、纯机械：

```cpp
    MSG msg;
    while (!x.done) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0) { PostQuitMessage((int)msg.wParam); break; }  // put WM_QUIT back
        if (got < 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
```

### R-4（建议）错误分类：源文件打不开报成「写入失败」

`LzSolidAdvance`（`pack_core.cpp:760`）在源文件打不开时置 `e.io_error = true`，`LzWrite` 写盘失败也置同一个标志。`PackBuild` 只能统一映射成 `PackError::WriteFailed`（`pack_core.cpp:1321`）。用户看到的是「写入失败」加一个 `ERROR_FILE_NOT_FOUND`，容易往磁盘或权限方向排查。

建议给 `LzEncoder` / `LzOutcome` 加一个 `bool in_error`，在 `LzSolidAdvance` 里置位，映射到已有的 `PackError::InputOpen`。属于体验改进，可以留到下个版本。

### R-5（建议）陈旧的 `GetLastError()`

```cpp
    bool headerOk = archiveOffset > stub_size / 2 && SetFilePointer64(out.h, 0) && ReadFile(...) && ...;
    if (!headerOk || !SetFilePointer64(out.h, archiveOffset)) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
```

`headerOk` 为假的原因通常是判断条件本身（文件被截断、首两字节不是 `MZ`），而不是某次 Win32 调用失败，此时 `GetLastError()` 是上一次调用残留的值，报出来的文案会误导。建议把两种失败分开：

```cpp
    if (!headerOk) {
        return cleanupFail(PackError::WriteFailed, L"stub header invalid after resource patch");
    }
    if (!SetFilePointer64(out.h, archiveOffset)) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
```

### R-6（建议）唯一编译告警

```
src/pack_core.cpp:1430:13: warning: this condition has identical branches [-Wduplicated-branches]
    if (fileSize > f.size) totalRaw += fileSize - f.size; else totalRaw -= f.size - fileSize;
```

两个分支在无符号回绕下等价，并成一行即可（`totalRaw` 恒不小于 `f.size`，减法不会真正下溢到语义之外）：

```cpp
            totalRaw = totalRaw + fileSize - f.size;
```

### R-7（建议）设置文件的写盘细节

`preset.cpp:72` 的临时文件名是固定的 `<file>.tmp`。两个 FolderPack 实例（同一用户的文档夹）同时自动保存会撞上：第二个 `CreateFileW(..., 0 /* 不共享 */)` 直接失败，这次保存被丢弃。加 PID 即可：

```cpp
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
```

另外 `ReadTextFile` / `WriteTextFile` / `MoveFileExW` 三处都用的原始路径，超过 260 字符（文档夹被重定向到很深的 UNC 路径时会遇到）就静默失败，与仓库其他位置统一使用 `MakeLongPath` 的做法不一致。建议三处一并包上 `MakeLongPath`。

### R-8（建议）`IsValidRelPath` 不拒设备名

`sfx.cpp:359` 已经拒绝了绝对路径、盘符、`.`/`..`、结尾空格或点、`< > " | ? *` 与控制字符，但没拒 `CON`、`NUL`、`PRN`、`AUX`、`COM1`–`COM9`、`LPT1`–`LPT9`。打包器不可能从真实目录扫出这些名字，所以只有手工构造的包才走得到；后果是释放出一个怪文件或失败。补齐判定（去掉扩展名后比较）即可，不影响格式。

### R-9（清理）悬空注释

`ui_util.cpp:133-135` 还留着一段描述「火焰下面那根 ember bar」的注释，图形代码已经删掉了。删掉注释或补回图形，二选一。

### R-10（应修）发布二进制里的构建机路径

出包前的泄漏扫描（`cat -v exe | tr -c '[:print:]\n' '\n' | grep -iE "SysBackup|w64devkit|Users\.<用户名>"`）翻出两条：

```
<构建根目录>/third_party/miniz/miniz_tdef.c
<构建根目录>/third_party/miniz/miniz_tinfl.c
```

根因在 `build.sh`：编译参数里没有 `-DNDEBUG`，miniz 的 `MZ_ASSERT` 就是 `assert()`，展开后把 `__FILE__`（构建机绝对路径）与整段断言文本一起烧进 `.rdata`。`FolderPack.exe` 和 `stub.exe` 都中招，前者还把用户拿到的工具暴露成「构建机上的某个目录」。

修法是在 `CXXFLAGS` 与 `MINIZ_FLAGS` 上加 `-DNDEBUG`（`LZMA_FLAGS` 不必加：LZMA SDK 里没有 `assert`，已 grep 确认）。体积随之下降：

| 产物 | 修复前 | 修复后 | 差 |
| --- | --- | --- | --- |
| `FolderPack.exe` | 1459200 | 1454080 | −5120 |
| `build/stub.exe` | 404992 | 401920 | −3072 |
| `build/pack_cli.exe` | 353280 | 350720 | −2560 |

扫复：四个二进制 `SysBackup` / `w64devkit` / `Users.<用户名>` / `AIworkbuddy` / `*.cpp` / `*.c` 全零命中；剩下的绝对路径形态只有 manifest 里的 `http://schemas.microsoft.com/...`。导入表里仍有 msvcrt 的 `_assert`（静态库里自带的调用），但它不带任何路径，无害。

这一条顺带说明了一件事：之前那次「无泄漏」是假阴性——扫描模式写的是 POSIX 形路径（`/e/...`），而二进制里是 Windows 形（`E:/...`）。**泄漏扫描要用子串而不是路径形态**，否则永远扫不到。

### R-11（应修）三档架构：位数错配必须在打包期暴露

需求是「单文件要兼容 32 位场景」，于是成品分三档：仅 64 位、仅 32 位、双架构（32 位系统跑 A、64 位系统跑 B）。这条改动几乎全在 `sfx.cpp` 与 `pack_core.cpp` 的边界上，走查时按「哪一步可能把错误推到用户机器上」逐条过：

1. **stub 与声明位数的错配必须当场报错。** 打包器内置两个 stub（`RT_RCDATA` 101 / 103），选错档位时若只按界面选 stub、不校验 PE，用户会拿到一个「在 32 位系统上双击没反应、在 64 位系统上正常」的包——这种包在自己机器上永远复现不出来。做法：`PeMachine()` 读 `e_lfanew` → 校验 `PE\0\0` → 取 `machine`（`0x014c` i386 / `0x8664` x86-64），与 `Arch` 不一致即 `PackError::StubArchMismatch`，界面文案「释放模块位数不符 / Extractor stub does not match」。`tests/extra.sh` 第 4 组用两条反向用例（64 位 stub + `--arch=x86`、32 位 stub + `--arch=x64`）钉住它。
2. **架构位放 `ConfigHead::flags` 而不是新字段。** `kConfigArchMask = 0x00000300`，两位编码三态（`0x0100` x86、`0x0200` dual、全清 = 64 位），`0x0300` 未定义 → 按损坏处理（`CorruptText()`）。理由是不必动 `ConfigHead` 的对齐与既有解析路径；`ConfigHead` 只从 24 B 长到 28 B（末尾追加 `run64_len`），仍然一次读入。
3. **清单必须是中性架构。** `src/app.manifest` 的 `processorArchitecture="*"`。同一份清单会被焊进 64 位和 32 位两个 stub，写死任一边，另一边在加载资源时被系统拒绝——表现是**窗口发虚、没有任何报错**，比崩溃更难查。
4. **WOW64 的两个坑**（只影响双架构包，外壳是 32 位）：文件系统重定向是**按线程**的，主线程 / `WorkerThread` / `CleanupThread` 各要 `Wow64DisableWow64FsRedirection` 一次；`ExpandEnvironmentStrings` **不走**重定向，所以 `%ProgramFiles%` 要先换成 `%ProgramW6432%`、`%CommonProgramFiles%` 换成 `%CommonProgramW6432%`，否则「释放到程序目录」会落进 `Program Files (x86)`。
5. **界面上三档的语义要能自证。** 分段控件下面那行说明直接写「成品仍是 32 位程序（32 位系统原生运行、64 位系统经 WOW64），包里带两个启动程序，按系统各取其一」；「64 位程序」字段只在 `Arch::Dual && runChecked` 时可编辑，并有独立的三条拦截文案（留空 / 无效 / 与 32 位那个相同），都是「打包前」而不是「打包后」。

顺带修掉一处漂移：`preset.cpp` 里对 `tab` 的钳制还写着四页签时代的 `> 3`，而面板已经五个——`settings.ini` 存着 `tab=4` 时重启会静默退回「外观」。现在 `kBuilderLastTab` 在 `preset.h` 里定义，`kTabCount = kBuilderLastTab + 1`，钳制与页签条同源。

### 3.10 修复状态（2026-12-23 已落地）

10 项全部处理，归档格式（`kFormatVersion = 3`）与磁盘布局未改动，旧包仍可读。

| 编号 | 落点 | 做法 |
| --- | --- | --- |
| R-1 | `common.cpp` `Utf8ToWide` | 码页与标志在第一次转换后固定下来，两次调用共用；第三遍校验返回值，`got < n` 时 `resize` |
| R-2 | `builder.cpp` `WM_CLOSE` | 弹框返回后重判 `state != Building \|\| !thread`，成立则 `SaveStateNow` + `DestroyWindow` |
| R-3 | `ui_util.cpp` 新增 `NextMessage` / `PumpUntil` | 4 处嵌套循环改为调用它们，`WM_QUIT` 在唯一一处 `PostQuitMessage` 回去 |
| R-4 | `pack_core.cpp` `LzEncoder` / `LzOutcome` | 新增 `src_code` + `bad_file`，源侧失败映射 `InputOpen` / `ReadFailed` 并带文件名 |
| R-5 | `pack_core.cpp` `PackBuild` | 拆成两条判断：PE 头异常 → `NoStub`，不再引用陈旧的 `GetLastError()` |
| R-6 | `pack_core.cpp` 大小差 | 改成 `(int64_t)` 有符号增量，告警消失 |
| R-7 | `preset.cpp` 读写 | 临时名带 PID，读写与 `MoveFileExW` 全部过 `MakeLongPath` |
| R-8 | `sfx.cpp` `IsValidRelPath` | 新增 `IsReservedDeviceName`，逐段拒绝 `CON`/`NUL`/`PRN`/`AUX`/`COM1-9`/`LPT1-9`（含带扩展名形式） |
| R-9 | `ui_util.cpp` `DrawBrandMark` | 删除悬空注释 |
| R-10 | `build.sh` | `CXXFLAGS` 与 `MINIZ_FLAGS` 加 `-DNDEBUG`，`assert` 连同 `__FILE__` 一起消失 |

与本节建议补丁的三处差异，都是实现时判断更合适的写法：

- **R-1 回退到 ANSI 码页（`CP_ACP`）而不是宽松 UTF-8**。宽松 UTF-8 会把 GBK 字节逐个变成 `U+FFFD`，设置文件能读出来但内容仍是乱码；按 ANSI 重读才能还原用户真正写下的路径。带 `ok` 的调用点（`sfx.cpp` 的 `take()`）依旧得到 `ok = false`，损坏包仍然判「已损坏」。
- **R-5 用 `PackError::NoStub` 而不是新增文案**。界面上它对应「内部错误 / 缺少内置的释放模块」，正好是「内置 stub 不可用」的正确处置建议；新写一条英文串会破坏双语对照。
- **R-6 用有符号增量**（`totalRaw + ((int64_t)fileSize - (int64_t)f.size)`）而不是 `totalRaw + fileSize - f.size`。后者同样正确，但读的人要自己论证无符号不会回绕；有符号写法把「两个方向都可能」直接写在类型上。

验证：

- `./build.sh` 六步全过，零告警；严格口径（`-Wshadow -Wformat=2 -Wimplicit-fallthrough -Wduplicated-cond -Wduplicated-branches -Wlogical-op`）重编 7 个 `.cpp`，同样零告警。
- `./tests/regress.sh` 四步全绿（含 R-8 之后的 `IsValidRelPath` 改动）。
- R-1 用一次性探针实测：UTF-8 字节 → `ok=1`、`中文`；GBK 字节（`D6 D0 CE C4`）不传 `ok` → 正确解出 `中文`（修复前是 4 个 `L'\0'`）；GBK 字节传 `ok` → `ok=0`，契约未变。

### 3.11 三档架构的落地（2026-12-24）

| 落点 | 做法 |
| --- | --- |
| `build.sh` | 新增第 4 步 `SFX stub（32 位）`，用 `D:/w64devkit/bin/i686-w64-mingw32-g++` 编出 `build/stub32.exe`；`windres` 显式传 `--preprocessor=…/i686-w64-mingw32-cpp.exe`（裸名字会调 PATH 上的 64 位预处理器，把 `.res` 标成 `x86-64` 被 i686 链接器拒） |
| `src/format.h` | `kFormatVersion = 4`；`ConfigHead` 24 → 28 B（`run64_len`）；`kConfigArchMask` / `kConfigArchX86` / `kConfigArchDual` |
| `src/pack_core.cpp` | `Arch` 三态 + `PeMachine()`；`PackBuild` 校验 stub 位数与 `Arch` 一致，不一致返回 `StubArchMismatch`；`run_path_x64` 写进头部 |
| `src/sfx.cpp` | 同一份源码编出两个 stub；`Arch::Dual` 时按 `IsWow64Process` 选 `run_path_x64`；三处 `Wow64DisableWow64FsRedirection`（主线程 / `WorkerThread` / `CleanupThread`）；`%ProgramFiles%` / `%CommonProgramFiles%` 先换成 `W6432` 变体 |
| `src/app.manifest` | `processorArchitecture="*"`（中性架构，两个位数共用同一份） |
| `src/builder.cpp` | 第五个页签「架构」+ 分段控件 + 「64 位程序」字段（仅 `Dual` 且勾了「释放后运行」时可编辑）+ 三条打包前拦截 |
| `src/preset.h` / `preset.cpp` | `kBuilderLastTab` 作为页签数量的唯一来源，`kTabCount` 由它派生；新增 `arch=0|1|2` 与 `run64=` 的持久化 |
| `tests/pack_cli.cpp` / `tests/extra.sh` | `--arch=x64|x86|dual`、`--run64=`；新增第 4 组 14 条断言 |

验证（本轮实测）：

- `./build.sh` 七步零告警；`FolderPack.exe` 1789952 B、`build/stub.exe` 406016 B（PE32+）、`build/stub32.exe` 310272 B（`pei-i386`）。
- `./tests/regress.sh` 四步全绿；`./tests/extra.sh` 四组 30+ 条全 `ok`，其中第 4 组含 `x64` / `x86` / `dual` 的 PE machine 与架构位、双启动程序、两条错配拦截、`x86` 与 `dual` 在 WOW64 下解包后 `content identical`。
- 界面三种档位各出一次包，`tools/dump_fpk.py` 核对：`gui_x64.exe` → `pe=0x8664` / `arch=x64-only`；`gui_x86.exe` → `pe=0x014c` / `arch=x86-only`；`gui_dual.exe` → `pe=0x014c` / `arch=dual` / `run64='app64.exe'`。
- 双架构包双击实测：64 位系统上拉起的是 64 位启动程序（被拉起的程序把自己的位数写进 `launched.txt`，读回 `arch=x64`）。
- 泄漏扫描 8 个产物（含三个成品包）全部 0 命中。

两处顺带修的界面/文档问题，都是「功能变了但描述没跟上」这一类：

1. 「关于」卡片的「运行环境」原来写 `Windows 7 及以上 · x64`，在成品可以选 32 位之后会被读成「包只有 64 位」。改为 `Windows 7 及以上 · 成品支持 32 / 64 位`。
2. `docs/screenshots/` 里所有整窗截图重拍一遍（页签从 4 个变 5 个、完成态底栏多了「重新打包」）。之前混着 986×715 与 960×697 两种尺寸——那是任务栏占位不同导致 `ComputeScale` 取到的 `fit` 不同，不是代码问题，但同一份 README 里两种尺寸看着就是没收拾干净。

## 4. 走查中确认的亮点

这些不是客套，是逐行看过之后认为值得保留的设计，改动时不要顺手抹掉：

1. **签名包兼容**（`sfx.cpp:396`）：用 PE 证书表定位「逻辑文件尾」，并且要求 `certOffset + certSize == fileSize` 才采信，其余情况回退物理文件尾；随后 footer/header/config/meta 四层 CRC 复验。损坏的 PE 头只能让包读不出来，不能改变解读出的字节。
2. **分层校验链**（`LoadArchive`）：路径合法性、元数据边界逐项夹紧、`kEntrySolidRaw` / `kEntryBcj` 位合法性、`solidRawPos` 必须连续、`rawEndMax == rawSum`、`sh.uncomp_size == streamRawSum`、`total_compressed - sh.comp_size == sizeof(SolidHead) + rawSum`。任一条不成立都判「已损坏」。
3. **原子落盘**：打包器与设置文件都走 `.tmp` + `FlushFileBuffers` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)`，失败分支一定删临时文件。断电或崩溃不会留下半个包。
4. **属性恢复白名单**（`kRestorableAttrs`）：只回写 READONLY/HIDDEN/SYSTEM/ARCHIVE/NOT_CONTENT_INDEXED，结构位与卷位（DIRECTORY、REPARSE_POINT、COMPRESSED、ENCRYPTED）绝不回写；目录属性与时间戳在所有文件写完后**倒序**恢复，避开了「建子文件会刷新父目录时间」这个坑。
5. **取消与失败走同一条回滚**：`CleanupCreated` 倒序删链接 → 文件 → 目录，删之前先 `ClearReadOnly`。
6. **扫描的确定性**：跳过 `FILE_ATTRIBUTE_REPARSE_POINT`（防递归符号链接）、深度上限 128、`CompareStringOrdinal` 排序，同一份输入永远产出同一份包，回归脚本才可能逐字节比对。
7. **进度与取消跨线程**：`new ProgressMsg` + `PostMessageW`，投递失败立刻 `delete`；`cancel` 是 `std::atomic<bool>`；进度节流 33 ms，UI 线程不会被打爆。
8. **对话框范式统一**：`WM_NCCREATE` 存 `lpCreateParams`、`WM_ERASEBKGND` 返回 1、双缓冲 `BitBlt`、嵌套循环 + `EnableWindow(owner, FALSE)`，三处（`PromptCtx` / `MsgCtx` / `ConfirmCtx`）同构；`~PromptCtx` 负责删 HBRUSH 与 HFONT，`~BackBuffer` 负责删 DC 与位图，没有靠「记得手动释放」。
9. **破坏性操作的按钮语义**：确认框里回车默认走安全答案（`MsgChoose(*m, !m->destructive)`），覆盖与删除类操作的主按钮是火星橙而非墨蓝，颜色和风险绑在一起。
10. **紧凑的构建脚本**：`-ffunction-sections` + `--gc-sections` 让 stub 只带解包器，`_7ZIP_ST` 省掉线程版 LZMA，`miniz_tdef` 只为满足 wrapper 表存在。这些取舍都写在注释里，后来的人不会误以为可以随便删。

## 5. 发版检查单

- [x] `./build.sh` 七步全过（第 4 步是 32 位 stub，见 §3.11）
- [x] 严格警告全量编译零 error、零告警（R-6 已修）
- [x] `./tests/regress.sh` 四步全绿
- [x] `./tests/extra.sh` 四组全绿（损坏包 / ANSI 设置 / 全不压缩目录 / 三档架构）
- [x] 双语界面（中文 / 英文）各页截图齐备，`docs/screenshots/` 21 张
- [x] 版本号三处一致：`src/version.h`（1.1.0）、`src/app.manifest`（1.1.0.0）、页眉胶囊（`v1.1`）与关于卡片（`1.1.0.0`）
- [x] DPI：150% 缩放下布局与字体不重叠、不裁切
- [x] 签名包：追加证书表后仍逐字节解出同一份内容
- [x] 超长路径（≥260 字符）打包与释放
- [x] 只读属性、隐藏属性、空文件夹、中文目录名
- [x] 取消打包 → 无残留 `.tmp`、无半成品输出
- [x] 发布二进制无工具链 / 构建机路径泄漏（R-10，四个产物全零命中）
- [x] 发布包 `dist/FolderPack-1.1.0-win64.zip` 解压后与构建产物逐字节一致
- [ ] 仓库尚未 `git init`，发版前建议先建库并打 tag（当前只有 `.gitignore`）；开源前的清理项见 `docs/OPEN_SOURCE.md` §8

## 6. 建议补充的测试（2026-12-23 已补，见 `tests/extra.sh`）

现有回归覆盖了「正常包」与「签名包」，另补了三块，都是这一轮走查里能明确写出期望结果的。三项已落地并跑通，做法与最初设想有两处调整，记在这里：

1. **损坏包**：`tests/corrupt.py` 每次只改一个字段，三种改法刻意落在不同层的完整性检查上——`footer archive_crc` 翻一位（只有校验和不一致，结构完全正常）、`meta_size` +4 KB（由 `header_crc` 覆盖）、`SolidHead::comp_size` +4 KB（两个 CRC 都不覆盖数据区，只能靠读取边界与解码器发现）。断言两条：解包器停在错误卡片上（静默包正常解完会自己关窗，进程还活着就是停在报错上），以及目标目录里一个文件都不剩（`CleanupCreated` 回滚）。
   - 原设想里的 `solidRawPos` 在 v3 格式里已不存在，原样区的边界由 `SolidHead::comp_size` 与 `MetaEntry::offset` 决定，故改测后者所在的结构。
2. **ANSI 设置文件**：`tests/settings_probe.cpp` 直接链接打包器用的 `preset.o`，比「转成 GBK 再启动界面」更接近被测代码，也不必改动用户文档夹里真实存在的 `settings.ini`。四条断言：UTF-8 块解回原文、ANSI 块解回原文、解出的文本里没有 NUL 填充、请求状态时 ANSI 字节仍被判为非 UTF-8（损坏包的契约）。系统码页为 65001 或该码页装不下测试路径时，脚本显式打印 `skip` 而不是假装通过。
3. **全不压缩目录**：`tests/extra.sh` 第三组用随机字节（200 KB / 150 KB / 16 KB）当素材，`LooksIncompressible` 按内容而不是扩展名判断，故素材名不影响结论。断言 `SolidHead codec=1`、`uncomp=0 comp=0`，再逐字节比对解出内容。
