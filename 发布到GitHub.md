# 发布到 GitHub

分三步：**推仓库** → **打 Release** → **验证**。

---

## 一、推仓库（放源码）

### 1. 建仓库

在 GitHub 上新建一个**空**仓库（不要勾选 README / .gitignore / License，我们已经有了）。

### 2. 本地初始化并推送

在 `开源/` 这个目录里执行：

```bash
git init
git add -A
git commit -m "Lanxu 1.0.0：C 实现的语言、前端三件套与专用浏览器"
git branch -M main
git remote add origin https://github.com/<你的账号>/lanxu.git
git push -u origin main
```

> 仓库里只有源码、文档、示例、测试和那个 223 KB 的 macOS 二进制。它远低于
> GitHub 的 100 MB 上限，但其它平台的人拉下来用不了，所以「开箱即用的整包」
> 另外走 Release。

### 3. 检查推上去的东西

打开仓库页面，应该看到**一堆平铺的文件**（没有子目录）：

```
lanxu                    可执行程序（macOS arm64，223 KB）
lanxu_browser.py         专用浏览器
主程序.c … 服务.c         12 个 .c
词法.h … 平台.h           9 个 .h
构建.sh  构建.cmd         一条命令重建
语法规则.md  使用说明.md  设计说明.md  实现参考.md
示例1-入门.lanxu  示例1-集合与迭代.lanxu
示例2-论坛.lanxu / .lxui / .lxss / .lxjs
示例3-商店.lanxu / .lxui / .lxss
用例-*.lanxu（19）  期望-*.txt（19）
对照测试.py  验收.py
README.md  CHANGELOG.md  LICENSE  发布到GitHub.md
ci.yml                   GitHub Actions 配置（可选，见下）
```

> **关于 CI**：配置在 `ci.yml` 里。GitHub 只认 `.github/workflows/` 这个固定
> 路径，想启用就建那一个文件夹把文件放进去；不想要 CI 就直接忽略/删掉，
> 不影响任何功能。

推上去之后 **Actions 会自动跑三平台测试**。第一次大概率看到 Windows 那个 job
失败——那是我没在真机上验证过的部分（见文末「已知风险」）。

---

## 二、打 Release（放可执行程序）

仓库推到 GitHub 之后，二进制通过 Release 分发。

### 方式 A：网页操作（推荐，最不容易错）

1. 打开仓库 → 右侧 **Releases** → **Draft a new release**
2. **Choose a tag** 输入 `v1.0.0` → 点 *Create new tag on publish*
3. **Release title** 填 `Lanxu 1.0.0`
4. **Description** 用下面这段（或直接用 `CHANGELOG.md` 的 1.0.0 一节）
5. 把这两个文件拖进 **Attach binaries** 区域：
   - `lanxu-1.0.0-全部文件.zip`（整个包，平铺结构）
   - `lanxu`（单个可执行文件，想只下解释器的人用）
6. 点 **Publish release**

### 方式 B：命令行（gh CLI）

```bash
gh release create v1.0.0 \
  ../lanxu-1.0.0-全部文件.zip \
  lanxu \
  --title "Lanxu 1.0.0" \
  --notes-file CHANGELOG.md
```

### Release 说明写什么

直接从 `CHANGELOG.md` 复制 1.0.0 那一节。**额外加一句最重要的话**：

```markdown
## 下载哪个？

- **只想跑程序**：下 `lanxu`，一个 223 KB 的文件，macOS（Apple 芯片）直接运行。
- **想要全套**：下 `lanxu-1.0.0-全部文件.zip`，解压出来是平铺的一堆文件：
  解释器、C 源码、文档、示例、测试，全部同一层，没有子目录。
- **Windows / Linux**：用上面那个 zip，解压后运行 `构建.sh`（Windows 用
  `构建.cmd`）自己编译。目前没有这两个平台的预编译二进制。
```

---

## 三、验证

Release 发布后，按用户视角走一遍：

```bash
# 1. 从 Release 页下载 zip，解压到干净目录
unzip lanxu-1.0.0-全部文件.zip
cd lanxu-1.0.0

# 2. 能不能跑
./lanxu 示例1-入门.lanxu

# 3. 自检 80 项 + 19 个金标准
python3 验收.py
python3 对照测试.py

# 4. 浏览器能不能弹出来
python3 lanxu_browser.py --serve 示例2-论坛.lanxu \
    --ui 示例2-论坛.lxui --css 示例2-论坛.lxss \
    --js 示例2-论坛.lxjs --domain Forum --title 澜序论坛
```

这四步我在本机走过，80/80 与 19/19 全过。

---

## 已知风险

| 风险 | 影响 | 建议 |
|---|---|---|
| **Windows 从未在真机构建过** | `构建.cmd` 可能报错；CI 的 windows job 是第一次真跑 | 先推仓库看 CI，红了按日志修；或在 README 里写明「Windows 尚未验证」 |
| **macOS 二进制是 arm64** | Intel Mac 跑不了 | 已在 README 说明；Intel 用户走源码包 |
| **二进制没有 Apple 公证** | 首次打开可能被 Gatekeeper 拦 | 在 README 加一句「首次打开若被拦，右键 → 打开」；或让用户 `xattr -d com.apple.quarantine lanxu` |
| **中文文件名** | 少数旧解压工具在 Windows 上会乱码 | 打包时已写 UTF-8 标志位；建议 Release 里注明「用系统自带解压或 7-Zip」 |

前两条建议我现在就补进 README。要补请说一声。

---

## 之后怎么发新版本

```bash
# 1. 改代码
# 2. 重建（产物直接覆盖 ./lanxu）
./构建.sh
# 3. 自测
python3 验收.py && python3 对照测试.py
# 4. 更新 CHANGELOG.md 的版本号
# 5. 提交
git add -A && git commit -m "1.0.1：…" && git push
# 6. 打 tag，并把「当前目录的全部文件」打成 zip 挂上去
gh release create v1.0.1 ../lanxu-1.0.1-全部文件.zip lanxu \
  --title "Lanxu 1.0.1" --notes-file CHANGELOG.md
```

打 zip 用系统命令即可（注意 `-X` 去掉 macOS 的扩展属性）：

```bash
cd .. && zip -rX lanxu-1.0.1-全部文件.zip 开源 \
  -x '开源/.git/*' '开源/__pycache__/*'
```
