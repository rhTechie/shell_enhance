# shell_enhance

`shell_enhance.ko` 是一个 SylixOS 内核模块，为 TinyShell 补充常用的 Linux 风格命令。

加载模块后可直接用 **`sh 文件.sh [参数 ...]`** 运行带分支、循环和条件判断的脚本，也可使用 `ensh`、`find`、`grep`、`encd`、`enrm` 和 `enhelp`。在终端执行一次 **`enmode`** 即可启用 Tab 补全、历史记录、管道、条件执行和增强版 `cd`、`rm`。看到 `[ENH ...]` 提示符后直接输入命令，例如 `dmesg | grep -i error`。

```text
[root@sylixos:/apps]# enmode
shell_enhance: enhanced mode ON
...
[ENH root@sylixos:/apps]# find /apps/ -type f -name "*.ko" | grep shell
/apps/shell_enhance.ko
[ENH root@sylixos:/apps]# A=1; B=2
[ENH root@sylixos:/apps]# enmode off
shell_enhance: enhanced mode OFF
...
[root@sylixos:/apps]#
```

**管道中的每一段都必须使用[管道支持的命令](#管道支持的命令)。** 单独执行原生命令不受这份列表限制。

## 安装与启用

下面以 SylixOS 3.9.0、RK3568J、`ARM64_GENERIC` 为例:

### 1. 在 Linux 开发机上编译

准备与板卡系统匹配的 SylixOS Base 和交叉编译工具链，确保能在终端运行 `aarch64-sylixos-elf-gcc`。在工程根目录的 [config.mk](config.mk) 中填写本机的 Base 绝对路径，并核对目标平台。若上级目录存在 `../config.mk`，构建系统会优先读取它。

```makefile
SYLIXOS_BASE_PATH := /workspace/code_workspace/workspace_3568/base_arm64_generic
PLATFORMS := ARM64_GENERIC
DEBUG_LEVEL := release
```

在工程根目录执行以下命令。将 `BASE` 改为与上面相同的路径。

```bash
BASE=/workspace/code_workspace/workspace_3568/base_arm64_generic
MK="$BASE/libsylixos/SylixOS/mktemp/multi-platform.mk"
make -f "$MK" clean && make -f "$MK" all
```

当前配置下，上传用的文件是 `build/ARM64_GENERIC/Release/strip/shell_enhance.ko`。

### 2. 上传并在板卡上加载

从工程根目录启动 FTP 客户端并登录板卡，在 **FTP 客户端** 中以二进制方式上传。也可以用 RealEvo 将同一文件上传到 `/apps/shell_enhance.ko`。

```text
binary
put build/ARM64_GENERIC/Release/strip/shell_enhance.ko /apps/shell_enhance.ko
bye
```

接下来都在 **板卡 TinyShell** 中操作。先确认文件和模块状态。

```text
ll /apps/shell_enhance.ko
chmod 755 /apps/shell_enhance.ko
sync
lsmod
```

如果 `lsmod` 中没有 `shell_enhance.ko`，执行加载命令。

```text
insmod /apps/shell_enhance.ko
```

**升级已加载的模块**时，上传新版后重启板卡，再用 `lsmod` 检查，未加载时才执行 `insmod`。TinyShell 保留已注册命令的函数指针，请勿强制卸载或改名重复加载。

### 3. 确认安装成功

在新开的板卡终端里逐行执行，等提示符返回后再输入下一行。

```text
enhelp
enmode status
enmode on
echo ready | grep -n ready
echo ready | grep -q missing
echo $?
enmode off
```

`enhelp` 应列出新增命令。新会话默认显示 `enhanced mode: OFF`。进入增强模式后，第一条管道输出 `1:ready`，第二条没有输出，紧接着的 `echo $?` 应显示 `1`。关闭增强模式后，提示符中的 `ENH` 消失。

如果提示 `command not found`，先用 `lsmod` 确认模块已加载，再用 `help -s 命令名` 检查该命令是否注册成功，并查看加载时有无 `cannot register` 提示。

## 命令速查

| 命令 | 作用 | 常用示例 |
| --- | --- | --- |
| `enmode` | 查看或切换当前会话的增强模式 | `enmode status` |
| `sh`、`ensh` | 运行 Linux 风格脚本 | `sh /tmp/check.sh /tmp/app.log` |
| `find` | 按文件名、类型或深度查找路径 | `find /apps/ -type f -name "*.ko"` |
| `grep` | 筛选包含指定文字的行 | `grep -in error /tmp/app.log` |
| `encd` | 切换目录、返回上次目录或主目录 | `encd -` |
| `enrm` | 删除多个文件或递归删除目录 | `enrm -v /tmp/se_demo/a` |
| `enhelp` | 列出模块命令和用法 | `enhelp` |

### sh 和 ensh — 运行脚本

上传以下内容为 `/tmp/check.sh`，在普通 TinyShell 或增强模式输入 `sh /tmp/check.sh /tmp/app.log`，再输入 `echo $?` 查看结果。可用 `ensh` 指定本模块的解释器。已有的 `shfile`、系统启动脚本和交互输入规则保持原样。脚本首行的 `#!/bin/sh` 按注释处理，需要显式调用解释器。

```sh
#!/bin/sh
if [ "$#" -ne 1 ] || [ ! -f "$1" ]; then
    echo "need a log file"
    exit 2
elif grep -qi error "$1"; then
    echo "errors in $1"
    exit 1
else
    echo "grep status $?"
fi

hits=0
for tag in ready started; do
    if grep -qi "$tag" "$1"; then
        hits=$((hits + 1))
    fi
done
echo "matched tags: $hits"
[ "$hits" -gt 0 ]
```

- 条件可用普通命令、[受支持的管道](#管道支持的命令)、`test` 或 `[ ... ]`。退出码 0 为真。`!` 取反，`&&`、`||` 同优先级，从左到右短路执行。请在方括号、运算符和操作数之间留空格。
- 支持嵌套 `if/elif/else/fi`、`while 条件; do ...; done`、`until 条件; do ...; done`、`for 名称 in 列表; do ...; done`。`for x; do ...; done` 或 `for x in "$@"` 遍历所有位置参数。`break`、`continue` 作用于最近一层循环。分号可换成换行，条件与关键字写在同一逻辑行，长表达式可用行末反斜杠续写。
- `test` 支持 `-z -n = == != < >`、十进制整数 `-eq -ne -lt -le -gt -ge`、文件 `-e -f -d -s -r -w -x -L -h -p -b -c -S`，以及 `!`、括号、`-a` 和 `-o`。需要短路时用 `[ ... ] && [ ... ]`。
- `name=value` 在脚本内赋值，等号两侧不留空格。`$name` 和 `${name}` 优先读取局部变量，再读取 TinyShell 变量，未定义值为空。`$0` 是文件名，`$1`、`${10}` 等是参数，`$#` 是参数个数，`$?` 是上一条命令的状态。双引号内展开，单引号内保持原文。每个词展开后仍是一个参数，包括空字符串。支持有符号 64 位十进制 `$((...))` 加减乘除、取余和括号。
- `true`、`:` 返回 0，`false` 返回 1。`exit [0..255]` 只结束脚本，省略状态时沿用上一条命令的结果。执行前检查块结构和命令列表语法。文件读取失败返回 1，语法错误、非法判断或算术错误返回 2，命令被中断返回 130 时停止脚本。运行中出错不会撤销先前的操作。
- 这是面向 TinyShell 的脚本子集。命令名须直接写出，暂不支持函数、`case`、命令替换、通配符展开、重定向、后台任务或嵌套调用 `sh`、`ensh`、`enmode`。TinyShell 会把参数中的 `<` 和 `>` 当成重定向，向原生命令传递这类参数时解释器会报错。原生命令沿用当前会话，`cd` 会改变会话工作目录，`cd` 和 `rm` 的行为取决于当前增强模式。
- 仅接受不超过 64 KiB 的普通文本文件，支持 LF、CRLF 和末行无换行。每条语句和展开后交给 TinyShell 的命令最多 511 字节，每段原生命令最多 127 个词（含命令名，为 TinyShell 自动插入的 exec 预留一项），脚本内置判断和 for 列表最多 128 个词，最多 64 个局部变量、16 层嵌套、2048 条内部指令和 100000 个执行步骤。

主机上执行 `make -C tests/commands clean run` 可运行回归测试。将 [ensh_smoke.sh](tests/scripts/ensh_smoke.sh) 上传到板卡 `/tmp`，执行 `sh /tmp/ensh_smoke.sh board 3` 应打印 `ENSH_PASS` 并返回 0，改为 `ensh /tmp/ensh_smoke.sh wrong 3` 应打印 `ENSH_BAD_ARGS` 并返回 23。

### enmode — 增强当前终端

在 TinyShell 提示符下直接输入 `enmode` 或 `enmode on`。开启后，`cd` 和 `rm` 分别采用 `encd` 和 `enrm` 的行为，提示符会随工作目录更新。其他终端的模式保持不变。

- `enmode status` 查看当前状态。重复输入 `enmode on` 会保持开启，不会再启动一层交互输入。
- 输入 `enmode off`、再次输入 `enmode` 或在编辑时按 Ctrl-D 可返回原生 TinyShell，保留当前工作目录。**`exit` 会关闭整个终端会话。**
- 非终端和后台线程无法开启增强模式。请勿在 `shfile` 脚本中调用 `enmode` 或 `enmode on`。它们可能与终端共用前台线程，导致脚本等待用户退出交互。关闭增强模式后仍可使用 `find`、`grep`、`encd`、`enrm` 等命令。

#### 管道支持的命令

- **单独执行**时，可直接输入板上已有的 TinyShell 命令，例如 `ifconfig`、`ll /apps/`、`uname -a`。
- **用 `;`、`&&` 或 `||` 连接**时，各条命令按顺序或条件执行。这三个运算符本身不限制命令范围，也不传递输出。
- **用 `|` 传递输出**时，首段、中间段和末段都必须受支持。例如 `A | B | C && D` 中，`A`、`B`、`C` 都要在列表中，`D` 不受管道列表限制。

当前管道只支持以下 9 个命令。在板上输入 `enhelp` 也能查看列表。

| 命令 | 在管道中的用法 |
| --- | --- |
| `dmesg`、`lsmod`、`ps`、`pwd`、`echo`、`find` | 通常放在开头，输出要处理的内容 |
| `cat FILE` | 必须指定一个文件，不读取上一段的输出 |
| `ls [PATH]` | 可省略路径，最多指定一个路径，每行输出一个名称 |
| `grep` | 筛选上一段的输出时省略文件名或用 `-`，可连续使用多次 |

下面几组示例展示了管道和条件执行的区别。

| 输入示例 | 执行结果 |
| --- | --- |
| `ifconfig && uname -a` | `ifconfig` 成功后执行 `uname -a`，两者都不参与管道 |
| `dmesg \| grep -i error` | 筛选包含 `error` 的内核日志，忽略大小写 |
| `dmesg \| grep -i error \| grep -i usb` | 逐次筛选，保留同时含有 `error` 和 `usb` 的行，忽略大小写 |
| `lsmod \| grep -q shell_enhance && uname -a` | 找到模块后执行 `uname -a`，它在管道之外 |
| `ifconfig \| grep inet` | 拒绝执行，首段 `ifconfig` 不支持管道 |
| `ls /apps/ \| sort \| grep .ko` | 拒绝执行，中间段 `sort` 不支持管道 |
| `dmesg \| grep -i error \| head -10` | 拒绝执行，末段 `head` 不支持管道 |

**组合命令会在执行前检查整行。** 只要有一个管道命令不受支持，即使它在可能跳过的分支中，整行都不会执行，退出码为 `2`。例如下面的 `echo ready` 也不会运行。

```text
[ENH root@sylixos:/apps]# echo ready; ll /apps/ | grep .ko
enmode: unsupported pipeline command at stage 2: ll
[ENH root@sylixos:/apps]# echo $?
2
```

报错中的 `stage 2` 从整行第一条命令开始计数，指这里的 `ll`。若只需筛选文件名，可改用 `ls /apps/ | grep .ko`。若要看权限、大小等详细信息，可单独执行 `ll /apps/`。

管道只把上一段的标准输出传给下一段，标准错误仍显示在终端。每段结束后才启动下一段，中间结果暂存在 `/tmp`，适合输出量有限且会自行结束的命令。更多细节见[管道、输入和中断](#管道输入和中断)。

#### 输入与补全

**Tab 只提供输入提示。** 当前 Base 未公开命令枚举接口，增强模式使用预设的常用命令表。没有补全提示时，仍可手动输入完整的原生命令单独执行。反过来，能补出 `uname` 也不代表可以执行 `uname -a | grep ARM`。

在行首或 `;`、`&&`、`||` 后可以补全常用命令。在 `|` 后补全命令名时，只提示[管道支持的命令](#管道支持的命令)。下面的 `<Tab>` 表示按一次 Tab 键。

```text
fin<Tab>/ap<Tab> -maxdepth 1 | gre<Tab>shell_enhance
```

在测试板上，这一行补全为 `find /apps/ -maxdepth 1 | grep shell_enhance`，回车后可看到 `/apps/shell_enhance.ko`。

- 在词尾按 Tab 补全常用命令和文件路径。命令唯一匹配时自动补空格，目录补 `/`。多个匹配会列出候选并补到最长公共前缀，没有匹配时保留输入。
- 路径含空格时，从路径开头使用双引号，例如 `cat "/tmp/two<Tab>`。TinyShell 会压缩单引号内的连续空格，因此只在双引号内补全含空格的路径。混用引号造成歧义时不补全。
- 当前目录下以 `-` 开头的文件名请加 `./` 前缀，例如 `cat ./-r<Tab>`，避免被当作选项。
- 支持以 `../`、`../../` 开头的路径。补全目录内的名称时，若回退会跨过符号链接、链接目标中含有 `..`，或在目录名后使用 `..`（如 `cat docs/../re<Tab>`），Tab 会保留原输入。链接名本身仍可能补出并带上 `/`。
- 补全不展开变量。当前命令从开头到光标之间出现 `$` 时暂停补全，避免变量值改变引号和空格的解析。补全会过滤含 TinyShell 保留字节 `0xfe`、`0xff` 或其他特殊字符的文件名。
- 左右键移动光标，上下键浏览本次增强会话最近 8 条命令，返回最新位置可恢复未提交的草稿。Ctrl-U 清空输入，Ctrl-C 取消当前行。每行最多 511 字节，超长输入整行丢弃。

#### 一行执行多条命令

```text
SE_DEMO=123; echo $SE_DEMO
SE_LABEL="lab 1; rack 2"; echo ready
dmesg | grep -i error
find /apps/ -type f -name "shell_enhance.ko" | grep -q .ko && echo found || echo missing
```

| 运算符 | 什么时候执行右侧 |
| --- | --- |
| `A \| B` | A 输出结束后，用它的标准输出作为 B 的标准输入 |
| `A && B` | A 的退出码为 0 时执行 B |
| `A \|\| B` | A 的退出码非 0 时执行 B，中断除外 |
| `A ; B` | 无论 A 成功或失败都继续执行 B，中断除外 |

先组合管道，再从左到右判断同级的 `&&` 和 `||`。分号用于分隔命令组，也可以放在末尾。

`echo $?` 显示上一个实际执行的命令或管道的退出码。跳过的分支不改写退出码。例如，上例输出 `missing` 后，退出码来自 `echo missing`。要查看 `grep` 的退出码，去掉 `&& echo found || echo missing` 再执行。

| 退出码 | 含义 |
| --- | --- |
| `0` | 命令成功 |
| `1` | 命令执行失败、管道转存失败或 `grep` 没有匹配行 |
| `2` | 表达式语法错误、管道命令不受支持，或子命令返回 2 |
| `127` | 找不到命令 |
| `130` | 编辑时取消输入，或命令中断并停止整条表达式，包括 `\|\|` 和 `;` 后的命令 |

### find — 按条件查找文件

```text
find . -maxdepth 1
find /apps/ -type f -name "*.ko"
find /apps/ /tmp/ -maxdepth 1 -type d
find /apps/ -name "[sS]*.ko" -print
```

省略起点时从当前目录 `.` 开始。起点深度为 0，`-maxdepth 1` 只检查起点和直接子项。`-type f` 选普通文件，`-type d` 选目录，`-type l` 选符号链接。`-name` 只匹配文件名，支持 `*`、`?` 和 `[...]`。`-print` 是默认动作。

查找完成返回 0，即使没有结果也一样。路径或读写错误返回 1，用法错误返回 2。如果需要判断是否找到文件，可在增强模式下用 `grep -q` 检查输出。

### grep — 筛选文本行

第一行需要已有日志文件，请把路径替换为板上的实际文件。后四行需要先开启增强模式。

```text
grep -in error /tmp/app.log
echo Build_OK | grep -in build
ls /apps/ | grep -c .ko
ls /apps/ | grep -v -e .ko -e .so
ls /apps/ | grep -q shell_enhance.ko && echo found
```

`-i` 忽略大小写，`-n` 显示行号，`-c` 统计选中的行数，`-v` 反选。多个 `-e` 表示匹配任意一个模式。`-q` 静默判断是否命中，适合配合 `&&` 和 `||`。

选中至少一行返回 0，未选中任何行返回 1，出错返回 2。`-q` 一旦选中一行就返回 0，即使之前某个文件读取失败。

### encd — 在目录间往返

```text
encd /apps/
encd /tmp
encd -
encd
```

按顺序执行时，第三行返回 `/apps` 并打印路径，第四行回到当前用户的主目录。也可以用 `~` 或 `~/子目录`。同一会话的 `cd` 和 `encd` 共享上一次成功切换前的目录，首次切换前执行 `encd -` 会提示没有上次目录。

### enrm — 删除文件和目录

**删除操作无法撤销。** 以下示例需要先开启增强模式。每行都先尝试创建练习目录，只有创建成功才继续。若目录已存在，整行会停在 `mkdir`，请换一个未使用的目录名。

```text
mkdir /tmp/se_demo && touch /tmp/se_demo/a && enrm -v /tmp/se_demo/a && enrm -r /tmp/se_demo
mkdir /tmp/se_demo && enrm -f /tmp/se_demo/missing && enrm -r /tmp/se_demo
mkdir /tmp/se_demo && touch /tmp/se_demo/a && enrm -rv /tmp/se_demo
```

`-v` 打印已删除的路径，`-r` 递归删除目录，`-f` 忽略不存在的路径并跳过普通文件的占用检查，其他错误仍会报告。可以一次指定多个路径。文件名以 `-` 开头时，用 `--` 结束选项解析。

### enhelp — 在板上查看帮助

`enhelp` 列出所有模块命令。TinyShell 的 `help -s` 可以查询单条命令。要查看完整选项，可在 `encd`、`enrm`、`find` 或 `grep` 后加 `--help`。

```text
enhelp
help -s enmode
find --help
grep --help
```

## SylixOS 注意事项

### 交互模式下的原生命令与组合表达式

- 普通命令整行交给 TinyShell 执行，`ls` 和 `cat` 保留系统行为，重定向和后台执行按原生语法处理，例如 `echo demo >/tmp/demo.txt`，重定向符紧贴文件名。只有引号外且未经转义的 `|`、`;`、`&&` 和 `||` 才会触发组合表达式解析。
- 组合表达式通过整行检查后，运行中出错不会撤销已完成的命令。执行 `enmode off` 会结束本行及本次增强交互。
- 在组合表达式中，每段只写一个赋值，用 `A=1; B=2` 分隔。赋值更新 TinyShell 的全局变量，其他会话也能读取。带空格的值用引号包住。TinyShell 双引号会抑制变量展开，读取变量可直接用 `echo $A`。
- 行尾反斜杠可续行，合并后仍限 511 字节。组合表达式不支持单独的 `&` 或段尾 `^`。TinyShell 可能将引号内的 `<` 和 `>` 解释为重定向符，避免在管道里混用重定向。

### 管道、输入和中断

- [管道命令列表](#管道支持的命令)只限制参与 `|` 的命令。原生 `ll` 中断后可能遗留目录资源，外部 `uname` 的错误输出可能混入管道，因此两者不参与管道。
- 如果管道输出不完整或提示 `pipeline transfer failed`，请检查 `/tmp` 是否可写、空间是否足够。
- **管道退出码**通常取最后一段的结果，可能覆盖上游命令的失败。管道中的 `cat`、`ls` 打开或读取输入失败，以及临时文件转存失败，都会停止当前管道并返回 1。
- 管道中的 `cat` 只接受一个文件，不读标准输入或命名管道（FIFO），缺少末尾换行时会补上。`ls` 每行输出一个名称，省略 `.` 和 `..`。普通文件路径末尾请勿加 `/`，否则可能显示空行。两者的路径都支持 `$NAME` 和 `${NAME}`。
- `grep` 使用固定字符串匹配（`-F`），不支持正则表达式。`grep .ko` 匹配包含字面文字 `.ko` 的行，查找以 `.ko` 结尾的文件请用 `find -name "*.ko"`。省略文件或写 `-` 时从标准输入读取。FIFO 路径作为文件参数会返回 2，请通过标准输入传入数据。
- 编辑时按 Ctrl-C 取消当前行。中断 `find`、`grep`、前台 `sleep` 或管道工作线程时，命令返回 130 并回到增强提示符。若恰好在线程启动前按下，TinyShell 可能延迟处理中断。其他同步原生命令收到 Ctrl-C 时可能触发 TinyShell 重启，此时需重新输入 `enmode`。

### 为什么 `find /apps` 查不到文件

在测试板上，`/apps` 是指向 `/media/sdcard4/apps` 的符号链接。`find` 默认不跟随符号链接，以免沿链接重复遍历。**要查这个链接指向的目录，请写 `/apps/`**。普通目录不需要额外加斜杠。

| 命令 | 在测试板上的结果 |
| --- | --- |
| `find /apps -type l` | 输出链接本身 `/apps` |
| `find /apps -name "*.ko"` | 只检查链接名 `apps`，没有匹配结果 |
| `find /apps/ -name "*.ko"` | 进入目标目录查找，输出如 `/apps/shell_enhance.ko` |
| `find . -name "*.ko"` | 已在 `/apps` 中时，直接从当前目录查找 |

末尾的 `/` 只影响指定的起点，遍历途中仍不跟随其他符号链接。当前版本没有 `-H`、`-L` 或 `-P` 选项。

### 删除保护

`enrm` 默认拒绝删除根目录的直接子项，如 `/apps`。只有确认目标后才考虑使用 `--allow-top`。即使加了该选项，根目录 `/`、当前工作目录及其祖先仍受保护。删除符号链接时只删除链接本身。增强模式下的 `rm` 也遵循这些规则。
