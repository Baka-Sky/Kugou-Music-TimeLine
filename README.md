# Kugou Music TimeLine（酷狗音乐时间轴监视器）

![截图](docs/screenshot-main.png)

一个 Windows 桌面小工具，用 **C# / WPF / .NET 11（net11.0-windows）** 编写，实时读取酷狗音乐 PC 客户端当前播放歌曲的进度，以毫秒（`.000`）精度显示时间轴。窗口为固定 16:10（1086×693，不可缩放/最大化）布局：左侧为主界面（封面、歌名、进度、歌词与提示），右侧为 12 项诊断信息与收藏按钮。

> 非官方项目，与酷狗音乐官方无任何关联。使用前请阅读文末的[版权与免责声明](#版权与免责声明)。

---

## 目录

- [演示视频](#演示视频)
- [功能](#功能)
- [为什么常规手段拿不到时间轴](#为什么常规手段拿不到时间轴)
- [无参数模式：从头逆向酷狗进程内存](#无参数模式从头逆向酷狗进程内存)
- [可选进阶：调试端口（CDP）模式](#可选进阶调试端口cdp模式)
- [获取条件与开启步骤](#获取条件与开启步骤)
- [如何添加启动参数](#如何添加启动参数)
- [构建与运行](#构建与运行)
- [其他 APP 如何接入](#其他-app-如何接入)
- [为什么不用 Rust，而是用 C#](#为什么不用-rust而是用-c)
- [项目结构](#项目结构)
- [已知限制与注意事项](#已知限制与注意事项)
- [版权与免责声明](#版权与免责声明)

---

## 演示视频

<video controls width="780" poster="docs/screenshot-main.png">
  <source src="docs/demo.mp4" type="video/mp4" />
  你的浏览器不支持 video 标签，请[点击观看演示视频](docs/demo.mp4)。
</video>

[▶ 点击观看 / 下载演示视频（docs/demo.mp4，约 53 秒，1080p60）](docs/demo.mp4)

> 如果当前页面无法内嵌播放，可点击上方链接或打开[原始视频直链](https://github.com/Baka-Sky/Kugou-Music-TimeLine/raw/main/docs/demo.mp4)。

---

## 功能

- **零配置无参数模式（默认）**：**无需给酷狗添加任何启动参数**。通过构造函数特征码动态定位酷狗播放器对象（x64 20.1.x 使用特征码 + 字段自检/动态回退；32 位 20.0.x / 10.x 使用各自构造特征与虚表扫描补丁），只读获取当前进度（100ns 精度，显示到 `.000`）与总时长；播放状态与封面优先走微软 SMTC 官方 API，32 位旧版通过采样进度是否推进推断播放/暂停。
- **版本兼容**：x64 `20.1.71.28046`、`20.1.22.27795` 与 32 位 `20.0.81.27563`、`10.1.93.25473` 均已实测通过（详见[版本兼容性](#版本兼容性实测)）。
- **实时进度**：读取酷狗当前歌曲进度，大号数字显示 `mm:ss.fff`，精确到 `.000`。
- **歌曲信息**：歌名/歌手优先来自微软 SMTC（`Windows.Media.Control`），SMTC 不可用时回退酷狗主窗口标题；封面通过 SMTC 读取，无需任何启动参数。
- **时间轴控件**：
  - 进度条实时跟随酷狗（包括你在酷狗界面里任意点击、拖动进度条后的位置变化）。
  - 鼠标悬停显示该位置的时间（`.000`）。
  - **左键点击或拖动时间轴可跳转酷狗播放进度**（松开鼠标时触发一次，精确到毫秒）：x64 20.1.x 无参数模式调用酷狗自身 `kgplayer` seek 方法，调试端口模式通过 `SuperCall(841)` 的 `seek` 动作；32 位 20.0.x / 10.x 暂不支持内存 seek。
  - 时间轴下方显示范围起点 `00:00.000` 与总时长（含 `.000`）；顶部总时长同样显示到 `.000`。
- **自动连接 / 重连**：自动识别本机正在运行的酷狗进程，酷狗启动或重启后自动连接，断线自动重连。
- **可选调试端口模式（CDP）**：如果酷狗带 `--remote_debug_port` 参数启动，程序会自动升级到调试端口模式，额外支持封面显示、点击/拖动跳转进度、播放/暂停控制，并用于收藏同步。
- **平滑显示**：约 25ms 轮询一次原始进度（原始精度 100ns），配合本机 `Stopwatch` 插值和 0.5x–1.5x 平滑追平，让 `.000` 读数不因上报抖动而抽动。
- **实时歌词（逐字/逐词高亮 + 当前词箭头）**：移植 Lyricify Lyrics Helper 的酷狗歌词获取流程（搜索歌曲 → 歌词候选检索 → KRC 下载 → Base64/异或/zlib 解压 → KRC 逐字时间解析）。界面显示当前歌词行，已唱部分绿色、当前正在唱的字符/词青色，并按该词的时间比例从左到右填充进度（唱到一半时文字前半青色、后半灰色），`↑` 箭头固定在当前词/字正下方，仅在切换到下一个词/字时跳转；另显示上一行/下一行歌词与当前行翻译（KRC `[language:]` 数据，展示在当前歌词上方），切歌与拖动时间轴时自动同步。
- **BPM 实时检测**：通过 WASAPI 回环捕获系统正在播放的音频，计算能量起音包络并做自相关分析，实时估算歌曲 BPM 显示在界面右上角；连续静音时显示 `BPM --`。
- **界面字体**：全局使用 HarmonyOS Sans SC（鸿蒙字体），随程序内嵌于程序集（`Fonts/` 目录，附 `LICENSE.txt`）。
- **诊断面板与收藏**：16:10 窗口右侧显示播放/数据来源/歌曲三组共 12 项诊断信息（当前状态、采样进度、播放倍率、稳定器修正、距上次采样、时间轴来源、读取内存耗时、SMTC 获取状态、歌曲 ID、歌曲 ID 校验、播放品质、收藏状态）。收藏按钮通过酷狗页面桥接接口（`SuperCall`：681 歌单列表、940 收藏状态、36 收藏、939 取消收藏）实时读写酷狗账号「我喜欢」，状态以酷狗返回为准，并每 1.5 秒轮询一次，在酷狗客户端内直接收藏/取消收藏也会同步到本程序；无参数模式下需要酷狗开启调试端口才能在酷狗侧查询/切换收藏（点击收藏时会提示并提供「重启酷狗并连接」入口）。

---

## 为什么常规手段拿不到时间轴

### 1. SMTC：Windows 唯一通用的媒体通道，但酷狗不上报时间轴

Windows 提供的通用媒体控制接口是 **SMTC（System Media Transport Controls）**，对应 API 为 `Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager`（WinRT）。任何第三方应用想通用地读取"其他播放器正在播什么、播到哪了"，正常只能走 SMTC。

对酷狗 20.1.71.28046 实测结果：

- ✅ 能拿到会话：`SourceAppUserModelId = KuGou.exe`
- ✅ 能拿到歌曲元数据：`Title`、`Artist`、`AlbumTitle`、封面等
- ✅ 能拿到播放状态：`PlaybackStatus = Playing / Paused`
- ❌ **时间轴字段全部是默认值：**

```text
pos       = 00:00:00
start     = 00:00:00
end       = 00:00:00
minSeek   = 00:00:00
maxSeek   = 00:00:00
lastUpdated = 1601-01-01T08:00:00.0000000+08:00   // 默认空值
```

- 调用 `TryChangePlaybackPositionAsync(...)` 虽然返回 `True`，但实际播放位置不会变化，也不会触发 `TimelinePropertiesChanged`。

也就是说，酷狗只实现了 SMTC 的"媒体信息 + 播放状态"部分，**没有实现时间轴（Timeline）上报**。SMTC 又是 Windows 唯一的通用媒体通道，所以任何依赖 SMTC 读取进度的软件（包括各类桌面歌词、媒体监控、Lyricify 一类工具）都拿不到酷狗进度——**这是播放器侧的限制，不是调用方的问题**。

### 2. UI Automation / MSAA：主界面是自绘窗口，读不到控件

那退一步，用 Windows UI Automation 读取酷狗窗口里的进度条或时间文本行不行？也不行：

- 酷狗主窗口类名为 `kugou_ui`，界面是自绘的（DirectUI + 内嵌 CEF 混合架构）。
- UIAutomation 树从主窗口往下只有一个 `Pane`（名称"酷狗音乐"），没有任何子控件，找不到 `ProgressBar`、`Slider` 或显示时间的 `Text`。
- 窗口标题只能提供 `歌手 - 歌名 - 酷狗音乐`，没有进度信息。

所以 **UIA / MSAA 路线也走不通**。

### 3. 结论

常规外部通道（SMTC、UIA、MSAA）都拿不到酷狗的时间轴。本项目通过两条路线解决：

- **默认无参数模式**：直接对酷狗主进程做只读内存逆向，拿到进度/时长/播放状态——不需要用户给酷狗加任何启动参数、不需要管理员权限。
- **可选调试端口模式（CDP）**：如果酷狗带调试参数启动，则通过其内置 CEF 页面桥接读取（还能获得封面与跳转能力）。

---

## 无参数模式：从头逆向酷狗进程内存

为了做到"不需要用户额外操作、不加任何参数"，本项目直接分析酷狗主进程（`KuGou.exe`，加载了 `kugou.dll` / `kgplayer.dll`）的可读内存，定位到了实时播放进度、总时长和播放状态的指针链。

### 逆向定位过程概要

1. 从官方页面桥接的 `864` 状态读取处理函数（`kugou.dll` RVA `0x100aa1c`）入手，跟踪它如何拼出 `progress` 字段：
   - 进度由 `kugou.dll + 0x2457C18` 处的全局单例对象链取得：

   ```text
   S = [kugou.dll + 0x2457C18]
   A = [S + 0x20]
   B = [A + 0x70]
   C = [B + 0x38]
   D = [C + 0x18]
   E = [D]
   P = [E + 0x1F8]
   progressTicks(100ns) = qword [P + 0x18]     // P+0x20 / P+0x28 为同值副本
   ```

   - 时长通过 `C` 的虚表槽 `+0x28` 确认：其内部调用 `ui.dll` 的字段读取函数，最终等价于：

   ```text
   Q = [E + 0x198]
   M = [Q + 0x30]
   R = [M + 0x798]
   durationMs = dword [R + 0x778] * 10
   ```

   - 播放状态通过在酷狗暂停/播放前后对 `R` 对象做内存差分定位：`dword [R + 0x870]`（1 = 播放中，0 = 暂停）。
   - 歌名/歌手来自酷狗主窗口标题（`歌手 - 歌名 - 酷狗音乐`），去掉固定后缀得到 `歌手 - 歌名`。

2. 读取部分使用 `OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION)` + `ReadProcessMemory`，只读不修改酷狗数据；与酷狗同用户权限即可（无需管理员），程序为 x64（`PlatformTarget=x64`）。跳转进度另行使用临时远程线程调用酷狗自身 seek 方法（见下）。

3. 实测在酷狗 **20.1.71.28046** 上：正常方式启动酷狗（不带任何参数）后，内存模式读到的 `progress` / `duration` / `playState` 与调试端口模式 `864` 返回值逐毫秒一致（进度精度 100ns、时长精确到 10ms、暂停状态一致）。

> 注意：以上是早期固定指针链方案，现已作为兼容回退路径；主读取路径改为下面更抗版本更新的特征定位方案。实现代码见 [`KugouMemoryReader.cs`](KugouMemoryReader.cs)。

### 更抗版本更新的定位（构造函数特征码 + 运行时自检）

固定“全局指针偏移链”（`kugou.dll+0x2457C18 → ...`）虽然读得准，但一次小更新导致 RVA/偏移变化就可能失效。为了降低版本风险，当前读取主路径改为特征码定位（思路参考 Gitee 开源项目 taskbar-lyrics-displayer 的酷狗进度插件）：

1. 不依赖固定全局指针偏移，而是在 `kugou.dll` 的 `.text` 段中按通配模式搜索播放器对象构造函数特征码（依次写入 4 个虚表指针并初始化 `+0x20/+0x28/+0x30/+0x38` 的机器码）；由首条 `lea` 的 RIP 相对位移解析虚表 RVA，只有全部命中指向同一虚表才接受。当前 `20.1.71.28046` 上唯一匹配虚表 RVA `0x1F4F960`。
2. 在酷狗进程的私有可写内存中扫描以该虚表地址开头的对象。当前版本字段为：`+0x40` = 当前播放位置、`+0xF8` = 总时长（单位均为 100ns），只读不写入、不注入。
3. 每次读取校验对象头虚表与位置/时长范围；对象失效（切歌/重启/内存回收）自动重新定位（最短 5 秒重试间隔）。
4. 若未来版本字段偏移变化，在定位到对象后会在对象内部动态寻找“随真实时间 1x 推进的 100ns 字段”和“合理常量时长字段”作为自愈回退；若构造函数特征码也变化，则回退旧的指针链；两者都失败则显示等待/不支持，不会展示错误时间。
5. 播放/暂停状态改由 **SMTC 官方 API**（`GetPlaybackInfo().PlaybackStatus`）提供，不再依赖内存中的状态字段。

> 说明：特征码与字段布局仍属于内存逆向，只是比固定地址/指针链更能承受小版本变化；如果酷狗大改播放器对象（构造函数/字段布局重构），仍需更新特征码与偏移。旧指针链保留作兼容回退与原生 seek 实现。

### 32 位旧版（20.0.x / 10.x）单独补丁

- `20.0.81.27563` 与 `10.1.93.25473` 为 32 位（WOW64）客户端，x64 的构造特征无法匹配；程序通过 `IsWow64Process` 识别 32 位酷狗后走独立的 x86 读取分支。
- 在 `kugou.dll` 的 `.text` 段中分别匹配两套 32 位播放器构造函数特征，解析唯一虚表地址：
  - `20.0.x`：虚表 `0x15588F4`，对象 `+0x98` 为时长（dword 毫秒）、`+0xA0` 为进度（100ns ticks，`+0xA8` 为 mixsongid）；
  - `10.x`：虚表 `0xF7D790`，对象 `+0x90` 为时长（dword 毫秒）、`+0x98` 为进度（100ns ticks，`+0xA0` 为 mixsongid）。
- 随后扫描私有可写内存定位以该虚表开头的播放器对象，读取并校验时长/进度；播放/暂停状态通过采样进度是否推进推断（暂停时进度冻结）。
- 该分支同样只读不写、不依赖固定全局指针；32 位旧版暂不支持 `Seek()`，调用时会返回明确提示。

### 封面：走微软 SMTC API

- SMTC 虽然拿不到酷狗时间轴，但酷狗会上报媒体元数据（标题、歌手、封面缩略图）。
- 程序通过 `Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager` 获取 `KuGou.exe` 会话，调用 `TryGetMediaPropertiesAsync()`，再通过 `Thumbnail.OpenReadAsync()` 读到封面 PNG/JPEG 字节流，转成 WPF `BitmapImage`。
- 每 500ms 刷新一次元数据，仅在检测到标题/歌手变化时重新读取封面，避免重复拉取。
- 实现见 [`SmtcMetadataReader.cs`](SmtcMetadataReader.cs)（通过 `net11.0-windows10.0.26100.0` 目标框架的 Windows SDK 投影自动引用）。

### 无参数模式跳转进度（seek）

- 逆向 `841` 处理函数的 `seek` 分支可知，酷狗内部链路为：
  `B（[A+0x70]）虚表 +0xd8` → 校验/通知观察者 → 从 `kugou.dll + 0x2457BF0` 取得全局单例 `G`，`H = [G+0x18]`（`kgplayer` 对象）→ 调用 `H` 虚表 `+0x50`（`kgplayer.dll+0xEE50`），参数为 `rcx = H`、`rdx = 目标位置（100ns ticks）`。
- 实测直接调用 `kgplayer` 这一 seek 方法即可精确跳转；实现方式为在酷狗进程内分配一小段临时 stub，通过 `CreateRemoteThread` 执行：
  `rcx = H; rdx = targetTicks; call [H.vtbl+0x50]`，随后短暂延迟循环（保持线程栈有效，等待酷狗异步 seek 任务完成）再返回并释放内存。
- 目标 ticks = 目标毫秒 × 10000；实测跳到 30% 位置后 200ms 内进度即到达目标并继续播放。
- 该功能需要以 `PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_CREATE_THREAD` 打开酷狗进程（同用户权限即可，无需管理员）；不修改酷狗文件、不持久注入，只临时创建一次线程；部分安全软件可能对远程线程敏感。
- 实现见 `KugouMemoryReader.cs` 的 `Seek()`。

---

## 可选进阶：调试端口（CDP）模式

> 以下内容仅在酷狗带 `--remote_debug_port` 等调试参数启动时生效，用于通过官方页面桥接读取/控制播放（可作为兼容/对照方案，并额外获得播放/暂停等控制与收藏同步）。默认无参数模式已支持进度与封面（x64 20.1.x 还支持跳转；32 位旧版暂不支持跳转），不需要阅读本节。

### 1. 酷狗内置的 CEF 页面与原生桥接

酷狗 20.x 虽然是自绘界面，但内部嵌入了 CEF（Chromium Embedded Framework）来承载部分官方网页，例如：

- `https://pc.service.kugou.com/yueku/...`（"为你推荐"、歌手页、歌单页等）
- `https://pc.service.kugou.com/search/2024/...`（搜索页）

这些网页里有一个原生 JS 桥接对象 `window.external`，提供：

```js
external.SuperCall(commandNumber, jsonArgs)
```

它把命令和参数传给酷狗原生层，原生层通过页面上的回调函数 `window[callbackName](jsonString)` 返回结果。

实测可用的命令号（会随版本变化，仅供研究参考）：

| 命令号 | 作用 | 参数示例 |
| --- | --- | --- |
| `864` | 读取当前播放信息（歌名、时长、原始进度、播放状态等） | `{"callback":"cb"}` |
| `841` | 播放 / 暂停 / 跳转进度 | `{"status":"play"}`、`{"status":"pause"}` 或 `{"status":"seek","position":<毫秒整数>}` |
| `842` | 设置音量 | `{"status":"50"}` |
| `846` | 读取当前音量 | `{}` |
| `45` | 播放队列（社区资料） | 队列 JSON |
| `681` | 获取用户收藏歌单列表（用于查找「我喜欢」的 `listId`） | `{}` |
| `940` | 查询歌曲收藏状态（返回 `data` 非空表示已收藏） | `{"songs":[{"mixsongid":"...","albumid":"...","hash":"...","filename":"..."}]}` |
| `36` | 添加歌曲到收藏歌单（`Files` 字段同酷狗页面 `buildSongFiles` 结构） | `{"Source":0,"Files":[...],"Count":"1","ListType":"2","ListName":"我喜欢","ListId":"<listId>","AddPlayQueue":"0"}` |
| `939` | 取消收藏当前歌曲 | `{"songs":[{"mixsongid":"...","albumid":"...","hash":"...","filename":"..."}]}` |

### 2. 给酷狗开启本地 CDP 调试端口

酷狗支持自己的 CEF 调试开关（注意是下划线版 `--remote_debug_port`，不是 Chromium 常见的 `--remote-debugging-port`）：

```text
--remote_debug_port=9225 --remote-debugging-address=127.0.0.1
```

带这两个参数启动后，酷狗会在本机回环地址开启 Chrome DevTools Protocol（CDP）端口（仅 `127.0.0.1`，不对局域网开放）。此时访问：

```http
GET http://127.0.0.1:9225/json/list
```

会返回页面目标列表，里面能找到 `pc.service.kugou.com` 的官方页面（例如"为你推荐"），每个目标带有 `webSocketDebuggerUrl`。

> 注意：如果酷狗已经用普通方式运行，单实例机制会忽略新传入的调试参数，必须先关闭所有酷狗进程再带参数启动。并且需要至少有一个官方页面（通常启动后会自动打开"为你推荐"；没有的话在酷狗里点开"推荐"页）。

### 3. 通过 CDP 调用 864 读取进度

通过 WebSocket 连接目标的 `webSocketDebuggerUrl`，发送 CDP 的 `Runtime.evaluate` 指令，并设置 `awaitPromise: true`、`returnByValue: true`，在页面里执行一段包装了 `SuperCall(864)` 的 Promise：

```js
(async () => {
  const call = (cmd) => new Promise((resolve, reject) => {
    const name = '__p_' + Math.random().toString(36).slice(2);
    const timer = setTimeout(() => reject(new Error('timeout')), 2500);
    window[name] = v => { clearTimeout(timer); delete window[name]; resolve(v); };
    try { external.SuperCall(cmd, JSON.stringify({ callback: name })); }
    catch (e) { clearTimeout(timer); reject(e); }
  });
  return await call(864);
})()
```

返回值是一个 JSON 字符串，例如：

```json
{
  "QueueSource": "{\"PanelInfo\":{\"ListID\":268445457,\"PanelID\":5}}",
  "album_id": "508824",
  "bitrate": "320000",
  "cover": "http://imge.kugou.com/stdmusic/120/20241205/20241205192509888516.jpg",
  "duration": "214000",
  "filename": "Justin Bieber、Ludacris - Baby",
  "hash": "8df5f64dd16b7324dab2fe81f1b1dba9",
  "mix_song_id": "39930678",
  "play_status": "playing",
  "progress": "205853437",
  "status": "1",
  "type": "song"
}
```

关键字段说明：

| 字段 | 含义 |
| --- | --- |
| `progress` | 当前进度，单位是 **100ns（TimeSpan tick）**。`205853437` = 20.5853437 秒 = 20585.3437 毫秒。`1 ms = 10000` |
| `duration` | 歌曲总时长，单位毫秒（`214000` = 214 秒） |
| `play_status` | 播放状态：`playing` / `paused`（该版本暂停时也会出现 `pasued`） |
| `filename` | `歌手 - 歌名` |
| `hash` | 歌曲标识，用于识别切歌 |
| `cover` | 封面图片 URL |
| `status` | `"1"` 表示有有效播放信息 |

### 4. 毫秒显示与平滑策略

- 实测 CDP 往返耗时约 1–4ms，但酷狗内部的 `progress` 大约每 50–100ms 更新一次，并不是每次读取都变化。
- 应用每 25ms 轮询一次 864：
  - 拿到新的原始进度时，把它锚定到本机 `Stopwatch` 时间戳；
  - 播放中按 `raw + 本地经过时间` 外推显示；
  - 原始值未变化期间继续平滑外推；新值到来时用单调保护避免几毫秒级的回跳；
  - 检测到 `progress` 突变（>300ms）或 `hash` / `filename` 变化时，视为用户在酷狗里点选了进度或切歌，立即重新锚定；
  - 暂停时停止外推，直接显示最后一帧原始值；
  - 与原始进度存在小幅偏差（≤500ms，例如跳转同步/原始进度分块更新）时不瞬间跳动，而是以 0.5x–1.5x 速度平滑追平；大幅跳变（换歌、在酷狗中外部跳转）才直接定位；
  - 最终读数钳制在 `[0, duration]`，向下取整到毫秒显示为 `.000`。

> 需要说明的是：原始数据本身是 100ns 精度，但酷狗上报刷新间隔约 50–100ms，且外部工具无法精确补偿音频输出缓冲延迟。因此 `.000` 是"基于原始 100ns 时钟的毫秒级显示"，不代表与声卡实际出声时刻严格同步到毫秒。

### 5. 控制能力与限制

- 桥接里验证到的控制有播放/暂停/跳转进度（841）与音量（842/846）。
- **跳转进度（seek）**：`SuperCall(841)` 的 `status` 除 `play` / `pause` 外还支持 `"seek"`，并读取 `position` 字段（单位：**毫秒整数**）：

  ```js
  external.SuperCall(841, JSON.stringify({ status: "seek", position: 60000 })); // 跳到 60 秒
  ```

  - 该命令没有回调确认，调用后由后续 864 轮询确认实际位置；
  - 实测发送 `position: 60000` 后约 200ms 内进度即变为 ~60.1s 并继续正常播放；
  - 本程序在时间轴上点击/拖动只是选择目标位置，**松开鼠标时**发送一次 seek，避免拖动过程中频繁跳转造成卡顿；发送后先乐观更新界面，再等待 864 回报同步，期间会忽略旧位置的回报以免界面闪回。
- 在酷狗自己的进度条上点击/拖动后，本程序会在下一次轮询（几十毫秒内）同步到新的播放位置。

### 6. 程序内部的实现路径

- [`KugouCdpClient.cs`](KugouCdpClient.cs)：
  - `HttpWebRequest` 请求 `http://127.0.0.1:9225/json/list`（显式 `Proxy = null`，避免系统代理干扰本地回环）；
  - 优先选择 `/yueku/` 或 `/search/2024/` 的官方页面目标；
  - `ClientWebSocket` 连接（携带 `Origin: http://127.0.0.1:9225`）；
  - 后台接收循环按 CDP `id` 匹配 `TaskCompletionSource` 返回结果；
  - 每次查询执行上述 Promise 包装脚本并解析 864 返回的 JSON。
- [`MainWindow.xaml.cs`](MainWindow.xaml.cs)：
  - 25ms 轮询循环 + 16ms 渲染计时器（UI 线程 `async/await`）；
  - 歌曲信息/封面更新、进度锚定与平滑、状态展示；
  - "重启酷狗并连接"：通过运行中进程路径 → 注册表 `HKCR\kugou\shell\open\command` → 常见安装目录定位 `KuGou.exe`，结束现有酷狗进程后带调试参数重启并等待连接。
- [`TimelineControl.cs`](TimelineControl.cs)：自绘时间轴（轨道、渐变进度、滑块、悬停时间气泡、拖动预览、点击/拖动松开发出 `SeekRequested`）。
- [`TimeFormat.cs`](TimeFormat.cs)：`.000` 时间与总时长格式化。

---

## 获取条件与开启步骤

**默认无参数模式**只需要满足下面条件 1、2：安装好酷狗、正常启动并播放音乐，再打开本程序即可自动连接，**不需要条件 3、4，也不需要任何启动参数**。

条件 3、4 仅用于**可选的调试端口模式**（通过酷狗官方页面桥接读取/控制播放，可用于兼容或对照；默认无参数模式不需要它们）。

要拿到进度，以下条件必须同时满足：

### 条件 1：Windows x64 + .NET 11 桌面运行时

- 系统：Windows 11 x64（本程序目标框架为 **.NET 11（net11.0-windows10.0.26100.0）**，需安装 .NET 11 Desktop Runtime）。
- **Windows 10 注意**：.NET 10/11 运行时在 Windows 10 上会因 CET 检查直接报 `Fatal error. Your Windows doesn't fully support CET.`，程序无法启动（编译阶段用 SDK 自带 `csc.exe` 也会同样报错）；如需在 Windows 10 运行，请将 `TargetFramework` 改为 `net8.0-windows10.0.26100.0` 并使用 .NET 8 Desktop Runtime 重新构建。

### 条件 2：安装并登录酷狗 PC 客户端

- 官方酷狗音乐 Windows 客户端，已实测版本 **20.1.71.28046**（x64 基准）、**20.1.22.27795**（x64）、**20.0.81.27563**（32 位）、**10.1.93.25473**（32 位）；其他 20.x 版本可尝试，若构造函数特征变化需重新适配。
- 需要已登录的酷狗客户端；收藏同步与可选调试端口模式需要酷狗能正常打开"为你推荐"等官方页面。

### 条件 3：带调试参数启动酷狗

酷狗的所有 `KuGou.exe` 进程必须先退出，然后用以下参数启动：

```powershell
# 1. 结束已有的酷狗进程（会中断当前播放）
Get-Process KuGou -ErrorAction SilentlyContinue | Stop-Process -Force

# 2. 带调试端口参数启动（路径替换成你的实际安装路径）
Start-Process 'D:\KGMusic\KuGou.exe' -ArgumentList '--remote_debug_port=9225 --remote-debugging-address=127.0.0.1'
```

要点：

- 参数是 **`--remote_debug_port=9225`**（下划线）和 `--remote-debugging-address=127.0.0.1`，两个都要带；
- 只对本机 `127.0.0.1` 开放，不需要管理员权限，也不需要改防火墙；
- 或者直接运行本程序，点击右上角「**重启酷狗并连接**」按钮，程序会自动完成上面两步。

### 条件 4：存在可用的官方页面目标

- 启动后酷狗通常会打开「为你推荐」页（`pc.service.kugou.com/yueku/2024/find/...`）；
- 如果没有，在酷狗客户端里点开 **推荐** 或 **搜索** 页面即可；
- 验证调试端口和页面列表：

```powershell
curl.exe http://127.0.0.1:9225/json/list
```

  正常应返回一个 JSON 数组，其中包含 `url` 为 `https://pc.service.kugou.com/...`、`type` 为 `page` 的目标。

满足以上条件后，直接运行本程序即可自动连接并显示实时时间。

---

## 如何添加启动参数

> 本节仅用于**可选的调试端口模式与收藏同步**。默认的无参数内存模式已支持进度与封面（x64 20.1.x 还支持跳转），不需要给酷狗添加任何参数，直接正常启动酷狗即可；32 位旧版暂不支持跳转。

酷狗需要带上以下两个参数启动，才会开启本地调试端口：

```text
--remote_debug_port=9225 --remote-debugging-address=127.0.0.1
```

> 注意是下划线版 **`--remote_debug_port`**，不是 Chromium 常见的 `--remote-debugging-port`；两个参数缺一不可。

### 方法一：用本程序一键重启（推荐）

运行 `KugouTimeline.exe`：未开启调试端口时点击收藏按钮，会显示「**重启酷狗并连接**」入口（或在调试端口模式下直接显示）。点击后程序会自动结束现有酷狗进程，并带上上述参数重新启动酷狗，随后自动连接。

### 方法二：修改快捷方式（永久生效）

1. 先完全退出酷狗：托盘图标右键 → 退出，或执行 `taskkill /F /IM KuGou.exe`。
2. 找到你平时启动酷狗的快捷方式（桌面 / 开始菜单 / 任务栏固定项），右键 →「属性」。
3. 在「目标(T)」输入框的**末尾追加参数**（前面保留一个空格），例如：

   ```text
   "D:\KGMusic\KuGou.exe" --remote_debug_port=9225 --remote-debugging-address=127.0.0.1
   ```

   路径以你机器上实际的 `KuGou.exe` 为准（常见为 `D:\KGMusic\KuGou.exe`，也可能是版本目录下的 `D:\KGMusic\20.x.x.x\KuGou.exe`）。
4. 点击「确定」保存。以后通过这个快捷方式启动酷狗，就会自动开启调试端口。

> 如果想恢复默认启动，把「目标」里追加的参数删掉保存即可。

### 方法三：命令行 / 脚本启动

**PowerShell：**

```powershell
Get-Process KuGou -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Process 'D:\KGMusic\KuGou.exe' -ArgumentList '--remote_debug_port=9225 --remote-debugging-address=127.0.0.1'
```

**CMD：**

```cmd
taskkill /F /IM KuGou.exe
start "" "D:\KGMusic\KuGou.exe" --remote_debug_port=9225 --remote-debugging-address=127.0.0.1
```

也可以把上面的命令保存成 `.bat` 或 `.ps1`，以后双击运行即可。

### 注意事项

- **必须先完全退出酷狗**：酷狗是单实例程序。如果已有普通方式启动的酷狗在运行，再带参数启动可能只会唤起旧实例，参数不会生效，9225 端口也不会开放。
- **参数生效检查**：

  ```powershell
  netstat -ano | findstr 9225
  curl.exe http://127.0.0.1:9225/json/list
  ```

  前者应看到 `127.0.0.1:9225 ... LISTENING`；后者应返回包含 `pc.service.kugou.com` 页面目标的 JSON 数组。
- **端口被占用 / 想换端口**：可以换成其他端口（如 `9230`），但本程序默认使用 `KugouCdpClient.DefaultPort = 9225`，需要同步修改并重新编译；第三方 APP 则自行按需配置。
- **只监听本机**：`--remote-debugging-address=127.0.0.1` 让端口仅绑定回环地址，不要改成 `0.0.0.0`，也不要做端口转发或暴露到局域网。
- **需要官方页面**：参数生效后，如果 `/json/list` 里没有 `pc.service.kugou.com` 的页面目标，在酷狗中点开「推荐」或「搜索」页即可。
- **普通启动的情况**：不带参数启动的酷狗不会开放调试端口；默认无参数模式仍可正常读取时间轴，但收藏同步/调试端口模式需要点击「重启酷狗并连接」或手动带参数启动。

---

## 构建与运行

### 环境

- Windows x64；
- .NET 11 SDK（或 MSBuild / Roslyn，首次 Restore 需要 NuGet 还原 `Microsoft.Windows.SDK.NET.Ref`）；
- .NET 11 Desktop Runtime（仅运行程序时需要；Windows 10 无法启动，见[条件 1](#条件-1windows-x64--net-11-桌面运行时)）。

### 构建

```powershell
dotnet build KugouTimeline.csproj -c Release -p:Platform=x64
```

或使用 MSBuild：

```powershell
MSBuild.exe KugouTimeline.csproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64
```

> 说明：如果本机 .NET SDK 为 10/11 且在编译时遇到 `Your Windows doesn't fully support CET`（SDK 自带 `csc.exe` 在 Windows 10 上会直接中止），可改用 Visual Studio 自带的 .NET Framework 版 Roslyn 编译器，例如：
>
> ```powershell
> MSBuild.exe KugouTimeline.csproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64 `
>   /p:CscToolPath="D:\VisualStudio\MSBuild\Current\Bin\Roslyn\" /p:CscToolExe=csc.exe /p:UseSharedCompilation=false
> ```

### 产物与运行

```text
KugouTimeline\bin\x64\Release\net11.0-windows10.0.26100.0\KugouTimeline.exe
```

双击运行；或先按[条件 3](#条件-3带调试参数启动酷狗)启动酷狗，再打开程序。

---

## 其他 APP 如何接入

其他程序（桌面歌词、OSD 悬浮窗、直播工具、Lyricify 智能引擎、自动化脚本等）想获得酷狗实时进度，有两条路线：

### 路线 0：无参数内存读取（推荐，用户无感）

直接复用 [`KugouMemoryReader.cs`](KugouMemoryReader.cs)（推荐走构造函数特征码定位，失败回退旧指针链；32 位 20.0.x / 10.x 自动走 x86 补丁）：

- 找到同时加载 `kgplayer.dll` 与 `kugou.dll` 的酷狗进程（通常也是主窗口进程）；
- x64 20.1.x 通过构造函数特征码解析虚表并在私有可写内存中定位播放器对象；32 位 20.0.x / 10.x 通过各自的 32 位构造特征解析虚表并扫描对象；按对象字段只读读取进度（100ns）与时长（x64 为 100ns ticks，x86 为 dword 毫秒），并做运行时自检与字段动态发现回退；
- 歌名/歌手优先复用 [`SmtcMetadataReader.cs`](SmtcMetadataReader.cs)（微软 SMTC API），不可用时 `GetWindowText` 回退主窗口标题；
- 封面/媒体元数据复用 `SmtcMetadataReader.cs`（微软 SMTC API）；
- x64 20.1.x 跳转进度复用 `KugouMemoryReader.Seek()`（临时远程线程调用酷狗 `kgplayer` 自身 seek 方法）；32 位旧版暂不支持；
- 不需要任何启动参数、不需要管理员权限、不需要用户做额外操作；
- 局限：内存特征在 `20.1.71` / `20.1.22` / `20.0.81` / `10.1.93` 上验证，酷狗升级后可能需要重新逆向；32 位旧版暂不支持 seek；x64 seek 依赖临时远程线程，部分安全软件可能拦截；当前未实现播放/暂停/上一首/下一首控制，收藏同步与这些控制需结合路线 A/B 的调试端口模式。

### 路线 A：直接复用本项目的 `KugouCdpClient.cs`（可选调试端口模式）

把 [`KugouCdpClient.cs`](KugouCdpClient.cs) 复制到你的 C# 项目中即可。它只依赖：

- `System.Net.WebSockets.ClientWebSocket`（.NET Framework 4.5+ / .NET Core / .NET 5+ 均可用）
- `JsonHelper.cs`（基于 `System.Text.Json` 的轻量 JSON 解析/序列化封装，net11 内置，无需额外 NuGet 包）

调用示例：

```csharp
var client = new KugouCdpClient(9225); // 酷狗需先按条件 3 启动
if (await client.TryConnectAsync())
{
    PlaybackSnapshot snap = await client.GetPlaybackAsync();
    double positionMs = snap.ProgressTicks100Ns / 10000.0; // 100ns -> ms
    double durationMs = snap.DurationMs;
    string state = snap.PlayStatus; // playing / paused / pasued
}
```

也可以直接参考 `MainWindow.xaml.cs` 里的锚定/插值逻辑实现平滑显示。

### 路线 B：按 CDP 协议自行实现（任意语言，可选调试端口模式）

任何语言只要能发 HTTP 请求和 WebSocket 即可接入：

1. **条件检查**：确认 `http://127.0.0.1:9225/json/list` 可访问，且存在 `pc.service.kugou.com` 的 `page` 目标（`/yueku/` 或 `/search/2024/`）。若没有，提示用户按"获取条件"重启酷狗并打开推荐页。
2. **连接 WebSocket**：连接目标中的 `webSocketDebuggerUrl`，握手时带上 `Origin: http://127.0.0.1:9225`。
3. **发送 CDP 指令**：

```json
{
  "id": 1,
  "method": "Runtime.evaluate",
  "params": {
    "expression": "(async()=>{const call=(cmd)=>new Promise((res,rej)=>{const n='__p_'+Math.random().toString(36).slice(2);const t=setTimeout(()=>rej(new Error('timeout')),2500);window[n]=v=>{clearTimeout(t);delete window[n];res(v);};try{external.SuperCall(cmd,JSON.stringify({callback:n}));}catch(e){clearTimeout(t);rej(e);}});return await call(864);})()",
    "returnByValue": true,
    "awaitPromise": true
  }
}
```

4. **解析结果**：等待同 `id` 的响应，取 `result.result.value`（JSON 字符串），再解析出 `progress`、`duration`、`play_status`、`filename`、`hash`、`cover` 等字段。
5. **换算与平滑**：

```text
positionMs = Number(progress) / 10000.0
durationMs = Number(duration)
```

  - 轮询间隔建议 25–50ms，不要更高频；
  - 播放中可用本地高精度时钟在两次原始更新之间插值；
  - 通过 `hash` / `filename` 识别切歌，通过 `progress` 突变（如 >300ms）识别 seek；
  - 暂停时停止插值。

### 控制播放（可选）

```js
external.SuperCall(841, JSON.stringify({ status: "pause" })); // 暂停
external.SuperCall(841, JSON.stringify({ status: "play" }));  // 继续播放
external.SuperCall(841, JSON.stringify({ status: "seek", position: 60000 })); // 跳转到 60 秒（position 单位：毫秒）
```

`seek` 没有回调确认，调用后建议轮询一次 864 验证 `progress` 是否接近目标位置（允许几百毫秒误差）。

### 接入注意事项

- **页面跳转/刷新**：酷狗切换页面后目标 id 和 `webSocketDebuggerUrl` 可能变化，需要重新请求 `/json/list` 并重连。
- **单实例限制**：酷狗在普通方式启动后，再次传入调试参数可能被单实例机制忽略；接入方如要自动开启，可参考本项目的"重启酷狗"流程（结束所有 `KuGou.exe` 后带参数启动）。
- **版本敏感**：`SuperCall` 命令号与返回字段属于客户端未公开接口，酷狗升级后可能改变；建议接入时做字段缺失/超时/断连兜底，并保留 SMTC 读取歌名/播放状态作为降级方案。
- **安全**：9225 端口仅绑定 `127.0.0.1`，不要做端口转发或暴露到局域网/公网；同机任意进程连接该端口即可读取媒体信息，请自行评估环境安全。
- **本程序没有对外提供 HTTP/WebSocket 服务**；其他 APP 接入要么引用代码，要么直接按上面的协议连接酷狗自身端口。

---

## 为什么不用 Rust，而是用 C#

1. **开发者只精通 C#**
   这个项目的目标是一个可靠、好改、能在 Windows 上直接运行的桌面小工具。用自己最熟悉的语言，能最快把功能做对、做稳，后续维护和排查问题成本也最低。领域逻辑集中在"定位酷狗进程/播放器对象或连接本地 CDP → 获取进度、歌词与元数据 → WPF 展示"，C# / WPF / `ClientWebSocket` / Win32 P/Invoke 都是 .NET 现成能力。

2. **语言不是这个项目的性能瓶颈**
   本项目的耗时几乎全在等待酷狗返回（本地 WebSocket RTT 约 1–4ms）和 25ms 轮询间隔上，没有任何 CPU 密集计算。换成 Rust 不会带来数量级提升，只会额外增加 GUI 框架、打包分发、运行时依赖和 FFI/维护成本。

3. **参考观点：[《别他妈使用 Rust 重写 Minecraft 的东西了》](https://cubk.cn/articles/stop-rewriting-minecraft-stuff-with-llm)**
   那篇文章尽管语气激烈、讨论的是 Minecraft 社区用 Rust/C++ 重写模组的现象，但核心观点可以概括为：
   - 编程语言只决定能力上限，**换语言重写本身并不等于质变**，不要迷信"用 Rust 重写一遍就飞升"；
   - 应该按**实际场景、生态和开发者能力**选语言，为了语言信仰而重写，反而容易产出结构奇怪、维护更差的代码；
   - 对绝大多数小而具体的工具场景，性能瓶颈根本不在语言，而在架构、协议和外部约束。
   
   本项目正是典型的小工具场景：瓶颈在酷狗客户端的未公开桥接和轮询机制，而不在 C# 本身。用 C# + WPF 实现是这个场景下最自然、最务实的选择。

---

## 项目结构

```text
KugouTimeline/
├─ App.xaml / App.xaml.cs          # WPF 应用入口与样式
├─ MainWindow.xaml / .xaml.cs      # 16:10 主界面：无参数内存模式优先 + 可选 CDP 模式、平滑渲染、歌词/收藏轮询
├─ KugouMemoryReader.cs            # 无参数模式：x64 特征码定位 + 32 位旧版补丁 + 动态字段校验/回退，Seek() 调用原生 seek
├─ SmtcMetadataReader.cs           # 封面/媒体元数据：微软 Windows.Media.Control（SMTC）API
├─ LyricsFetcher.cs                # 酷狗歌词获取：歌曲搜索、KRC 候选、下载解密、逐字解析与翻译
├─ BpmDetector.cs                  # WASAPI 回环采集 + 自相关 BPM 实时检测
├─ KugouCdpClient.cs               # 可选调试端口模式：CDP WebSocket + SuperCall(864/841/收藏 681/940/36/939)
├─ TimelineControl.cs              # 自绘时间轴控件（悬停时间、拖动预览、进度滑块）
├─ TimeFormat.cs                   # 毫秒/时长格式化
├─ JsonHelper.cs                   # System.Text.Json 轻量封装（替代 JavaScriptSerializer）
├─ KugouTimeline.csproj            # net11 WPF 项目文件
├─ Fonts/                          # HarmonyOS Sans SC 字体与许可证
├─ README.md
└─ docs/
   ├─ screenshot-main.png
   └─ demo.mp4                   # 演示视频（约 53 秒）
```

---

## 版本兼容性（实测）

在 Windows 10 22H2 上使用官方签名的安装包解包到独立目录（不改动原安装）实测：

| 酷狗版本 | 内存特征定位（时间轴） | SMTC 元数据/封面 | CDP 864 进度 | 收藏同步 | 时间轴 Seek |
| --- | --- | --- | --- | --- | --- |
| `20.1.71.28046`（基准） | 正常（构造特征唯一匹配，`+0x40`/`+0xF8`） | 正常 | 返回 `progress` | 正常 | 正常 |
| `20.1.22.27795` | 正常（构造特征匹配，字段布局相同） | 正常 | 返回 `progress` | 正常 | 内存 Seek 的固定 RVA 不匹配；CDP `841` seek 未生效 |
| `20.0.81.27563` | 正常（32 位 x86 补丁：构造特征定位 vtable `0x15588F4`，`+0x98` 时长 ms / `+0xA0` 进度 ticks） | 正常 | 不返回 `progress` 字段 | 正常 | 暂不支持（32 位旧版内存 Seek 未实现；CDP `841` seek 未生效） |
| `10.1.93.25473` | 正常（32 位 x86 补丁：构造特征定位 vtable `0xF7D790`，`+0x90` 时长 ms / `+0x98` 进度 ticks） | 标题/歌手/封面可用 | 不返回 `progress` 字段 | 正常 | 暂不支持（32 位旧版内存 Seek 未实现；CDP `841` seek 未生效） |

说明：

- 内存读取的“构造特征码 + 虚表扫描 + 字段自检/动态发现回退”在 x64 的 20.1.x（20.1.22、20.1.71）上可用。
- 20.0.x 与 10.x 为 32 位（WOW64）客户端，已加入单独补丁：从 `kugou.dll` 的 `.text` 中匹配各自的播放器构造函数特征，取出虚表地址后扫描私有可写内存定位播放器对象，读取 32 位时长（dword 毫秒）与 100ns 进度 ticks；播放/暂停状态通过采样进度是否推进推断。两版分别在 20.0.81.27563 与 10.1.93.25473 上实测通过（播放推进、暂停冻结、切歌更新）。
- 20.1.22 测试中修复了两处兼容性问题：对象字段偏移超出 `0x180` 时的读取越界，以及暂停时把静止字段误判为进度字段（现已加入“字段必须真实推进”的判断）。
- 20.0.x / 10.x 的 CDP 页面仍可读取歌名、时长、hash 并正常操作酷狗收藏（`681`/`940`/`36`/`939`），但 `864` 不提供 `progress`，因此旧版时间轴进度完全依赖 x86 内存读取。
- 32 位旧版目前只支持读取时间轴与播放状态，`Seek()` 会返回“当前酷狗版本（32 位旧版）暂不支持跳转进度”；其他 20.0.x / 10.x 小版本若构造函数特征变化，需要补充对应特征或按同一流程重新定位。

---

## 已知限制与注意事项

- **版本相关 / 未公开接口**：默认无参数模式依赖酷狗 `20.1.x`（x64）与 `20.0.x` / `10.x`（32 位）的内存特征与字段布局，可选调试端口模式依赖内部页面桥接，二者均非官方承诺兼容的接口，酷狗更新后可能失效，需要重新逆向或补充构造特征。
- **无参数模式说明**：读取为只读；x64 进度/时长主路径走构造函数特征码定位 + 运行时自检/动态字段回退（比固定地址更抗小版本更新），32 位旧版通过 x86 构造特征 + 虚表扫描读取进度/时长并推断播放状态；封面/播放状态优先走微软 SMTC 官方 API；x64 点击/拖动跳转进度依赖版本相关的原生 seek 调用（临时远程线程，不持久注入、不修改酷狗文件，部分安全软件可能敏感），32 位旧版暂不支持 seek；无参数模式暂未实现播放/暂停/上一首/下一首控制。
- **x64 与权限**：程序为 x64 构建，需与酷狗运行在相同用户权限下（同用户默认即可，无需管理员）；可读取 32 位（WOW64）酷狗进程。
- **跳转进度**：x64 20.1.x 无参数模式通过临时远程线程调用酷狗 `kgplayer` 自身 seek 方法；调试端口模式通过 `SuperCall(841)` 的 `{"status":"seek","position":<毫秒>}` 实现，松开鼠标时发送一次，无回调确认，位置由后续 864 轮询验证；32 位 20.0.x / 10.x 暂不支持内存 seek。目标与当前位置相差不足 150ms 时不会发送，避免无谓跳转。
- **跳转时声音会短暂停顿**：这是酷狗播放器自身 seek 的固有行为（在线歌曲需要从新位置重新解码/缓冲，酷狗自带的进度条跳转同理）；调试桥接只暴露了这一个 seek 接口，本程序能做的只是保证拖动过程中不连续发送、只在松手时发一次。
- **`.000` 的含义**：原始进度是 100ns tick，显示按毫秒向下取整并做本地时钟插值；但酷狗上报刷新约 50–100ms，且无法补偿声卡输出延迟，因此不应把它当作与声音逐采样对齐的绝对时钟。
- **切换歌曲/暂停/缓冲**：切歌由 `filename`/`hash` 变化识别；极短的缓冲状态切换可能有轻微跳变。
- **调试端口模式需要官方页面**（推荐页/搜索页）才有可调试目标；无参数模式不受此限制。
- **关闭本程序不会关闭酷狗**；调试端口模式下的「重启酷狗并连接」会先结束当前所有酷狗进程，正在播放的音乐会中断，需要重新播放。
- **网络**：封面优先由微软 SMTC 读取，调试端口模式下也可由酷狗返回的 URL 直接加载；歌词功能会向酷狗公开的歌词接口（`mobilecdn.kugou.com`、`lyrics.kugou.com`）发送歌名/歌手查询并下载 KRC；收藏同步通过酷狗本地页面桥接完成；程序本身不向外部服务器上传任何播放数据。
- **歌词匹配**：按歌名、歌手与时长自动匹配酷狗 KRC 歌词，纯音乐或酷狗曲库无歌词时显示“未找到歌词”；歌词来自酷狗歌词库，可能与实际播放版本存在时间偏差。
- **BPM 检测**：通过系统默认输出设备回环采集，需要正在播放声音；设备不可用或静音时显示 `BPM --`，结果基于能量起音包络自相关估算，节拍不明显的歌曲可能偏差。

---

## 参考与致谢

- [taskbar-lyrics-displayer](https://gitee.com/EPSDA/taskbar-lyrics-displayer) 的酷狗音乐进度插件公开了“构造函数特征码 → 虚表 → 对象”的定位思路及字段说明；本项目用 C# 独立实现，并增加了字段自检、动态字段发现回退、SMTC 播放状态融合与界面展示。
- 本项目早期还参考了酷狗官方页面桥接 `external.SuperCall` 的调试行为（仅用于可选 CDP 模式与逆向分析）。

## 版权与免责声明

- **版权**：Copyright (c) 2026 Baka-Sky。本项目源代码基于 [MIT License](LICENSE) 开源；转载请注明出处与本仓库链接。本项目为个人非官方项目。
- **商标与关联关系**：本项目与酷狗音乐、广州酷狗计算机科技有限公司及其关联公司**没有任何关联、合作、授权或认可关系**。"酷狗"、"酷狗音乐"、相关图标、界面、服务及商标归其权利人所有；本项目不包含、不修改、不再分发任何酷狗程序或第三方 SDK 文件。
- **技术合规**：本项目默认模式对用户本机已安装并运行的酷狗客户端主进程做内存读取（`OpenProcess` + `ReadProcessMemory`）以获取播放进度；封面通过微软 SMTC API（`Windows.Media.Control`）读取；点击跳转进度时会在酷狗进程内临时创建远程线程调用其自身 seek 方法后立即释放，不修改酷狗程序文件、不持久注入代码、不破解 DRM/加密、不下载或分发受版权保护的音频、不绕过会员或版权限制，也不会将用户的账号、Cookie、令牌或播放记录上传到任何第三方服务器（可选调试端口模式仅连接酷狗自身的本地回环调试端口，封面直接从酷狗返回的图片 URL 加载）。
- **使用风险**：本项目依赖未公开且可能随客户端版本变化的本地接口，可能因酷狗更新而失效，也可能引起播放中断或客户端行为异常。本软件按"原样"提供，不附带任何明示或默示的担保；因下载、安装或使用本项目（包括但不限于数据丢失、账号异常、客户端故障、法律合规风险）造成的任何直接或间接损失，作者均不承担责任。
- **合规使用**：请遵守你所在地区的法律法规以及酷狗音乐的用户协议/软件许可协议。本工具仅供学习、研究与个人非商业使用；如相关权利人认为本项目侵犯了其合法权益，请联系作者删除或调整相关内容。
