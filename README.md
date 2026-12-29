# shell_enhance

`shell_enhance.ko` 是一个 SylixOS 内核模块，为 TinyShell 补充常用的 Linux 风格命令。

- **加载模块后**，可直接使用 `find`、`grep`、`ensh`、`encd`、`enrm`、`enhelp` 和 `enmode`。此时 `cd` 和 `rm` 保持原有用法。
- **执行 `enmode on` 后**，当前会话的 `cd` 和 `rm` 分别采用 `encd` 和 `enrm` 的行为，提示符通常会显示 `ENH`。新会话默认关闭增强模式。

| 你想做的事 | 原来的操作 | 加载模块后 |
| --- | --- | --- |
| 一次设置两个变量 | 分两行输入 | `ensh 'A=1; B=2'` |
| 找出路径中含有 `shell` 的模块文件 | 逐层列目录、查看文件名 | `ensh 'find /apps/ -type f -name "*.ko" \| grep shell'` |
| 回到刚才的目录 | 重新输入路径 | 直接用 `encd -`，开启增强模式后也可用 `cd -` |

## 安装与启用

下面以已验证的 SylixOS 3.9.0、RK3568J、`ARM64_GENERIC` 为例。

> 仅在 SylixOS Base 3.9.0 上验证；
>
> 模块加载后会一直运行，不支持module_exit；
>
> 更新时需重启板卡，再用 insmod 加载新版模块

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

```text
enhelp
enmode status
ensh 'echo ready | grep -n ready'
```

`enhelp` 应列出新增命令。新会话显示 `enhanced mode: OFF` 是正常的，最后一行应输出 `1:ready`，表示管道和筛选都可用。

如果提示 `command not found`，先用 `lsmod` 确认模块已加载，再用 `help -s 命令名` 检查该命令是否注册成功，并查看加载时有无 `cannot register` 提示。

### 4. 用 enmode 切换增强模式（可选）

下面的例子先开启增强模式，进入 `/apps/` 后用 `cd -` 返回原目录，最后恢复内置命令的行为。

```text
enmode on
enmode status
cd /apps/
cd -
enmode off
```

开启后，提示符通常会变成 `[ENH root@sylixos:/root]#`。如果终端无法显示标记，以 `enmode status` 为准。直接执行 `enmode` 会切换当前状态，脚本中建议明确写 `on` 或 `off`。关闭模式后，所有新增命令仍然可用。

## 命令速查

| 命令 | 作用 | 常用示例 |
| --- | --- | --- |
| `ensh` | 在一行中执行多条命令，支持条件和管道 | `ensh 'pwd; ls'` |
| `find` | 按文件名、类型或深度查找路径 | `find /apps/ -type f -name "*.ko"` |
| `grep` | 筛选包含指定文字的行 | `grep -in error /tmp/app.log` |
| `encd` | 切换目录、返回上次目录或主目录 | `encd -` |
| `enrm` | 删除多个文件或递归删除目录 | `ensh 'mkdir /tmp/se_demo && enrm -rv /tmp/se_demo'` |
| `enhelp` | 列出模块命令和用法 | `enhelp` |
| `enmode` | 查看或切换当前会话的增强模式 | `enmode status` |

### ensh — 一行执行多条命令

将整条表达式放在一对引号里，把分号和管道符都写在引号内。下面是配置许可服务器的例子，执行前请换成自己的地址和端口。赋值会更新 TinyShell 的**全局变量**，其他会话也能读取。

```text
ensh 'LIC_SERVER_IP=10.13.104.221; LIC_SERVER_PORT=18000'
echo $LIC_SERVER_IP
echo $LIC_SERVER_PORT
```

下面四行分别演示赋值后立即读取、设置带空格的值、筛选系统日志、根据查找结果执行不同命令。

```text
ensh "SE_DEMO=123; echo $SE_DEMO"
ensh 'SE_LABEL="lab 1; rack 2"; echo ready'
ensh 'dmesg | grep -i error'
ensh 'find /apps/ -type f -name "shell_enhance.ko" | grep -q .ko && echo found || echo missing'
```

| 运算符 | 什么时候执行右侧 |
| --- | --- |
| `A \| B` | A 输出结束后，用它的标准输出作为 B 的标准输入 |
| `A && B` | A 的退出码为 0 时执行 B |
| `A \|\| B` | A 的退出码非 0 时执行 B，中断除外 |
| `A ; B` | 无论 A 成功或失败都继续执行 B，中断除外 |

先组合管道，再从左到右判断同级的 `&&` 和 `||`。分号用于分隔命令组，也可以放在末尾。

**查看执行结果**时，在下一行输入 `echo $?`。`ensh` 通常返回最后实际执行的命令的退出码。例如，上例输出 `missing` 后，退出码来自 `echo missing`。如果要直接判断 `grep` 是否命中，去掉 `&& echo found || echo missing` 再查看退出码。

| 退出码 | 含义 |
| --- | --- |
| `0` | 命令成功 |
| `1` | 命令执行失败、管道转存失败或 `grep` 没有匹配行 |
| `2` | 表达式语法错误，或子命令返回 2 |
| `127` | 找不到命令 |
| `130` | 执行中断，停止整条表达式，包括 `\|\|` 和 `;` 后的命令 |

### find — 按条件查找文件

```text
find . -maxdepth 1
find /apps/ -type f -name "*.ko"
find /apps/ /tmp/ -maxdepth 1 -type d
find /apps/ -name "[sS]*.ko" -print
```

省略起点时从当前目录 `.` 开始。起点深度为 0，`-maxdepth 1` 只检查起点和直接子项。`-type f` 选普通文件，`-type d` 选目录，`-type l` 选符号链接。`-name` 只匹配文件名，支持 `*`、`?` 和 `[...]`。`-print` 是默认动作。

查找完成返回 0，即使没有结果也一样。路径或读写错误返回 1，用法错误返回 2。如果需要判断是否找到文件，可以像上面的 `ensh` 示例一样用 `grep -q` 检查输出。

### grep — 筛选文本行

第一行需要已有日志文件，请把路径替换为板上的实际文件。后四行直接使用命令输出。

```text
grep -in error /tmp/app.log
ensh 'echo Build_OK | grep -in build'
ensh 'ls /apps/ | grep -c .ko'
ensh 'ls /apps/ | grep -v -e .ko -e .so'
ensh 'ls /apps/ | grep -q shell_enhance.ko && echo found'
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

**删除操作无法撤销。** 以下每行都先尝试创建练习目录，只有创建成功才继续。若目录已存在，整行会停在 `mkdir`，请换一个未使用的目录名。

```text
ensh 'mkdir /tmp/se_demo && touch /tmp/se_demo/a && enrm -v /tmp/se_demo/a && enrm -r /tmp/se_demo'
ensh 'mkdir /tmp/se_demo && enrm -f /tmp/se_demo/missing && enrm -r /tmp/se_demo'
ensh 'mkdir /tmp/se_demo && touch /tmp/se_demo/a && enrm -rv /tmp/se_demo'
```

`-v` 打印已删除的路径，`-r` 递归删除目录，`-f` 忽略不存在的路径并跳过普通文件的占用检查，其他错误仍会报告。可以一次指定多个路径。文件名以 `-` 开头时，用 `--` 结束选项解析。

### enhelp — 在板上查看帮助

`enhelp` 列出所有模块命令。TinyShell 的 `help -s` 可以查询单条命令。要查看完整选项，可在 `encd`、`enrm`、`find`、`grep` 或 `ensh` 后加 `--help`。

```text
enhelp
help -s enmode
find --help
grep --help
ensh --help
```

## SylixOS 注意事项

### 引号、变量和整行预检

- **只执行可信的表达式。** 在 TinyShell 3.9.0 上，整条输入最多 511 字节，包含 `ensh`、空格和外层引号。外层 Shell 会处理 `<` 和 `>`，即使放在引号内也应避免使用。
- 每段只写一个赋值。用 `ensh 'A=1; B=2'` 分隔赋值，`A=1 B=2` 和 `A=1 cmd` 会被拒绝。不支持单独的 `&`、段尾 `^`、嵌套 `ensh` 或多行表达式。
- 同一行先赋值再读取时，用外层双引号，如 `ensh "A=123; echo $A"`。外层单引号中的 `$A` 可能在进入 `ensh` 前就被展开。读到旧值或空值时，先检查引号。
- `ensh` 会在执行前检查整行，包括可能被跳过的分支。预检失败时整行都不执行。运行中出错不会撤销已完成的命令。

### 管道、输入和中断

- **可用命令**仅限 `cat FILE`、`dmesg`、`echo`、`find`、`grep`、`ls [PATH]`、`ps`、`pwd`。此限制只适用于管道。管道只传递标准输出，错误信息留在终端。
- **管道逐段执行**，中间结果先写入 `/tmp` 临时文件，再交给下一段，适合有限输出。如果输出不完整或提示 `pipeline transfer failed`，先检查 `/tmp` 是否可写、空间是否足够。
- **管道退出码**通常取最后一段的结果，可能覆盖上游命令的失败。`ensh` 内的 `cat`、`ls` 打开或读取输入失败，以及临时文件转存失败，都会停止当前管道并返回 1。
- `ensh` 内的 `cat` 只接受一个文件，不读标准输入或命名管道（FIFO），缺少末尾换行时会补上。`ls` 每行输出一个名称，省略 `.` 和 `..`。普通文件路径末尾请勿加 `/`，否则可能显示空行。两者的路径都支持 `$NAME` 和 `${NAME}`。
- `grep` 使用固定字符串匹配（`-F`），不支持正则表达式。`grep .ko` 匹配包含字面文字 `.ko` 的行，查找以 `.ko` 结尾的文件请用 `find -name "*.ko"`。省略文件或写 `-` 时从标准输入读取。FIFO 路径作为文件参数会返回 2，请通过标准输入传入数据。
- 用 Ctrl-C 中断正在执行的 `find`、`grep` 或管道工作线程时，命令返回 130。若恰好在线程启动前按下，TinyShell 可能延迟处理中断。命令仍在等待读取输入时，可再按一次 Ctrl-C。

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