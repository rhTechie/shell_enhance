# shell_enhance

`shell_enhance` 是 SylixOS TinyShell 的增强模块，用于补足常用命令与交互能力。板卡调试中，TinyShell 的部分内置命令功能被裁剪，此项目用于补齐常用命令、选项和交互能力，目标是让 TinyShell 的常用功能更完整、使用习惯更接近 Linux Shell。

## 快速开始

1. 将 `shell_enhance.ko` 上传到板卡的 `/apps/`，在板卡 Shell 中加载模块。

   ```text
   [root@sylixos:/root]# insmod /apps/shell_enhance.ko
   ```

2. 查看命令帮助和当前模式状态。

   ```text
   [root@sylixos:/root]# enhelp
   shell_enhance commands:
     encd [dir|-]
         change directory; '-' returns to previous directory; no arg goes home
     enrm [-r] [-f] [-v] [--allow-top] <path> ...
         remove files and directories
     --allow-top
         Allow removal of an entry directly under /, such as /testdir.
         By default, enrm refuses to remove these entries.
         The root directory / remains protected.

   Example: enrm -r --allow-top /testdir
     enhelp
         show shell_enhance command help
     enmode [on|off|status]
         enter/leave enhanced mode; cd/rm become enhanced in mode

   In enhanced mode, the built-in 'cd' and 'rm' commands use the encd and
   enrm semantics described above.
   [root@sylixos:/root]# enmode status
   enhanced mode: OFF
   ```

3. 执行 `enmode on` 开启增强模式。提示符中的 `ENH` 表示模式已开启。

   ```text
   [root@sylixos:/root]# enmode on
   shell_enhance: enhanced mode ON
   cd -> enhanced cd (cd - supported)
   rm -> enhanced rm (-r/-f/-v/--allow-top)
   prompt: [ENH ...]
   type 'enmode off' to exit
   [ENH root@sylixos:/root]# cd /apps/
   [ENH root@sylixos:/apps]# enmode off
   shell_enhance: enhanced mode OFF
   cd/rm restored to builtin behavior
   [root@sylixos:/apps]#
   ```

## 命令参考

- 增强模式关闭时，内置命令沿用 TinyShell 原有行为；开启后，内置命令按表中对应模块命令的行为执行

- 模块命令不受该开关影响，两种模式下都可直接使用

| 功能 | 内置命令 | 模块命令 | 模块提供的能力 |
| --- | --- | --- | --- |
| 模式管理 | — | `enmode` | 切换或查看当前会话的增强模式；<br />每个 Shell 会话独立保存自己的增强模式状态，`enmode` 的切换只对当前会话生效。 |
| 命令帮助 | — | `enhelp` | 查看模块命令说明 |
| 目录切换 | `cd` | `encd` | 参考 linux |
| 文件删除 | `rm` | `enrm` | 参考 linux，新增自定义参数 `--allow-top`保护根目录 |

  > 仅在 SylixOS Base 3.9.0 上验证；
  >
  > 模块加载后会一直运行，不支持module_exit；
  >
  > 更新时需重启板卡，再用 insmod 加载新版模块
