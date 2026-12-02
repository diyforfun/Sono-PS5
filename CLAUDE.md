# CLAUDE.md

> Sono-PS5：单页极简的 PS5 蓝牙音频控制台。底层蓝牙/A2DP/驱动代码沿用既有 GPL 载荷，命名空间 `aur`，数据目录 `/data/sono`。Web 界面在 `web/index.html`，`file:` 或 `?demo=1` 下自动进入演示模式。发布前不要提交或推送到 GitHub，除非用户明确要求。

## 构建与测试

- 主机单测：`tests/run.sh plain`
- PS5 载荷：`make`（需要 `TOOLCHAIN` 指向 ps5-payload-sdk）
- 发布版：`make clean release`，产物 `build/release/sono.elf`

`docs/` 说明程序的构建方式以及关于主机的调研成果；`docs/README.md` 是索引。修改某部分之前请先阅读该部分，并保持内容准确：代码变更时，应在同一次改动中更新描述它的文字。

## 界面约定

- 单一页面，不使用选项卡；所有设置与状态都在一屏内可滚动访问。
- 不出现任何旧品牌字样；英文/中文双语通过右上角按钮切换。
- 所有控件必须绑定 `src/service/web.cpp` 中真实存在的 API。
