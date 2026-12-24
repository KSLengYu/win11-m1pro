// SPDX-License-Identifier: MIT
import AppKit
import Foundation

// Native macOS AppKit Chinese guided installer GUI for J316s Windows 11 ARM64.
// Shells out to j316s-install.py --json so CLI and GUI stay 100% consistent.

private func runPythonCLI(_ scriptPath: String, _ args: [String]) -> (Int32, String) {
  let proc = Process()
  proc.executableURL = URL(fileURLWithPath: "/usr/bin/python3")
  proc.arguments = [scriptPath] + args
  let pipe = Pipe()
  proc.standardOutput = pipe
  proc.standardError = pipe
  do {
    try proc.run()
  } catch {
    return (-1, error.localizedDescription)
  }
  let data = pipe.fileHandleForReading.readDataToEndOfFile()
  proc.waitUntilExit()
  return (proc.terminationStatus, String(data: data, encoding: .utf8) ?? "")
}

private func runPrivilegedViaOsascript(_ command: String) -> (Int32, String) {
  let escaped = command
    .replacingOccurrences(of: "\\", with: "\\\\")
    .replacingOccurrences(of: "\"", with: "\\\"")
  let script = "do shell script \"\(escaped)\" with administrator privileges"
  let proc = Process()
  proc.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
  proc.arguments = ["-e", script]
  let pipe = Pipe()
  proc.standardOutput = pipe
  proc.standardError = pipe
  do {
    try proc.run()
  } catch {
    return (-1, error.localizedDescription)
  }
  let data = pipe.fileHandleForReading.readDataToEndOfFile()
  proc.waitUntilExit()
  return (proc.terminationStatus, String(data: data, encoding: .utf8) ?? "")
}

private func shellQuote(_ s: String) -> String {
  return "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'"
}

private func formatGiB(_ bytes: Double) -> String {
  return String(format: "%.2f GiB", bytes / (1024.0 * 1024.0 * 1024.0))
}

final class InstallerGuiController: NSObject, NSApplicationDelegate {
  private let isPreview: Bool
  private let cliScriptPath: String

  private var window: NSWindow!
  private var navControl: NSSegmentedControl!
  private var pageContainer: NSView!
  private var pages: [NSView] = []
  private var logView: NSTextView!

  // Tab 0: Preflight
  private var preflightSummary: NSTextField!
  private var preflightDetail: NSTextView!

  // Tab 1: Install
  private var isoField: NSTextField!
  private var bundleField: NSTextField!
  private var stubField: NSTextField!
  private var sizeSlider: NSSlider!
  private var sizeLabel: NSTextField!
  private var extractFwCheckbox: NSButton!
  private var stageRecoveryCheckbox: NSButton!
  private var installPlanView: NSTextView!
  private var guidanceLabel: NSTextField!

  // Tab 2: Firmware / Verify
  private var fwOutField: NSTextField!
  private var fwVerifyBundleField: NSTextField!
  private var fwResultView: NSTextView!

  // Tab 3: Uninstall
  private var uninstallView: NSTextView!
  private var uninstallCheck: NSButton!
  private var uninstallPhraseField: NSTextField!
  private var uninstallApplyButton: NSButton!
  private var uninstallDryRunPassed = false
  private let requiredPhrase = "卸载Windows并回收空间"

  init(preview: Bool) {
    self.isPreview = preview
    let envPath = ProcessInfo.processInfo.environment["AURORA_J316S_CLI"]
    if let envPath = envPath, FileManager.default.fileExists(atPath: envPath) {
      self.cliScriptPath = envPath
    } else {
      let bundled = Bundle.main.bundleURL
        .appendingPathComponent("Contents/Resources/scripts/j316s-install.py").path
      if FileManager.default.fileExists(atPath: bundled) {
        self.cliScriptPath = bundled
      } else {
        // Repo fallback when launched from build/
        self.cliScriptPath = Bundle.main.bundleURL
          .deletingLastPathComponent()
          .deletingLastPathComponent()
          .appendingPathComponent("j316s-install.py").path
      }
    }
    super.init()
  }

  func applicationDidFinishLaunching(_ notification: Notification) {
    buildMenu()
    buildWindow()
    window.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    refreshPreflight()
  }

  func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
    return true
  }

  private func buildMenu() {
    let main = NSMenu()
    let item = NSMenuItem()
    let menu = NSMenu()
    menu.addItem(withTitle: "退出 Aurora J316s 安装器", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
    item.submenu = menu
    main.addItem(item)
    NSApp.mainMenu = main
  }

  private func buildWindow() {
    let rect = NSRect(x: 0, y: 0, width: 920, height: 680)
    window = NSWindow(
      contentRect: rect,
      styleMask: [.titled, .closable, .miniaturizable],
      backing: .buffered,
      defer: false
    )
    window.title = isPreview ? "Aurora J316s 安装器（预览模式）" : "Aurora J316s Windows 11 安装器"
    window.center()

    let root = NSView(frame: rect)
    window.contentView = root

    let title = NSTextField(labelWithString: "Aurora J316s Windows 11 ARM64 安装器")
    title.font = NSFont.systemFont(ofSize: 20, weight: .semibold)
    title.frame = NSRect(x: 24, y: 634, width: 540, height: 28)
    root.addSubview(title)

    if isPreview {
      let badge = NSTextField(labelWithString: "预览模式（不会修改磁盘）")
      badge.font = NSFont.systemFont(ofSize: 12, weight: .medium)
      badge.textColor = NSColor.systemOrange
      badge.alignment = .right
      badge.frame = NSRect(x: 640, y: 638, width: 256, height: 20)
      root.addSubview(badge)
    }

    navControl = NSSegmentedControl(
      labels: ["1. 本机体检", "2. 一键安装 Windows 11", "3. 固件提取与校验", "4. 一键无损卸载"],
      trackingMode: .selectOne,
      target: self,
      action: #selector(tabChanged)
    )
    navControl.selectedSegment = 0
    navControl.frame = NSRect(x: 24, y: 590, width: 872, height: 30)
    root.addSubview(navControl)

    pageContainer = NSView(frame: NSRect(x: 24, y: 150, width: 872, height: 426))
    root.addSubview(pageContainer)

    pages = [buildPreflightPage(), buildInstallPage(), buildFirmwarePage(), buildUninstallPage()]
    for (idx, p) in pages.enumerated() {
      p.frame = pageContainer.bounds
      p.isHidden = (idx != 0)
      pageContainer.addSubview(p)
    }

    let logLabel = NSTextField(labelWithString: "实时操作日志")
    logLabel.font = NSFont.systemFont(ofSize: 12, weight: .medium)
    logLabel.textColor = NSColor.secondaryLabelColor
    logLabel.frame = NSRect(x: 24, y: 126, width: 200, height: 18)
    root.addSubview(logLabel)

    let logScroll = NSScrollView(frame: NSRect(x: 24, y: 16, width: 872, height: 108))
    logScroll.hasVerticalScroller = true
    logScroll.borderType = .bezelBorder
    logView = NSTextView(frame: logScroll.bounds)
    logView.isEditable = false
    logView.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
    logScroll.documentView = logView
    root.addSubview(logScroll)
  }

  private func appendLog(_ text: String) {
    DispatchQueue.main.async {
      let line = text.hasSuffix("\n") ? text : (text + "\n")
      self.logView.string += line
      self.logView.scrollToEndOfDocument(nil)
    }
  }

  private func makeTextArea(frame: NSRect) -> (NSScrollView, NSTextView) {
    let scroll = NSScrollView(frame: frame)
    scroll.hasVerticalScroller = true
    scroll.borderType = .bezelBorder
    let tv = NSTextView(frame: scroll.bounds)
    tv.isEditable = false
    tv.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
    scroll.documentView = tv
    return (scroll, tv)
  }

  // MARK: - Tab 0: Preflight
  private func buildPreflightPage() -> NSView {
    let v = NSView(frame: pageContainer.bounds)
    preflightSummary = NSTextField(labelWithString: "正在读取本机硬件与 APFS 缩容边界…")
    preflightSummary.font = NSFont.systemFont(ofSize: 15, weight: .semibold)
    preflightSummary.frame = NSRect(x: 0, y: 390, width: 700, height: 24)
    v.addSubview(preflightSummary)

    let refreshBtn = NSButton(title: "重新体检", target: self, action: #selector(refreshPreflight))
    refreshBtn.bezelStyle = .rounded
    refreshBtn.frame = NSRect(x: 752, y: 386, width: 120, height: 30)
    v.addSubview(refreshBtn)

    let (sc, tv) = makeTextArea(frame: NSRect(x: 0, y: 12, width: 872, height: 364))
    preflightDetail = tv
    v.addSubview(sc)
    return v
  }

  @objc private func refreshPreflight() {
    if isPreview {
      preflightSummary.stringValue = "MacBookPro18,1 (J316s / M1 Pro) · macOS 26.6.2 [预览模拟]"
      preflightDetail.string = """
        [预览模式]
        物理磁盘: disk0 (500.3 GB)
        主 macOS 容器: disk0s2 (439.4 GB)
        APFS 硬最小值: 399.9 GB
        APFS 推荐最小值: 410.7 GB
        受保护分区:
          - disk0s1 (Apple_APFS_ISC)
          - disk0s6 (Apple_APFS_Recovery)
        已检测到现有 Windows 环境:
          - disk0s3 (stub)
          - disk0s4 (WINESP)
          - disk0s5 (WINDOWS)
        """
      appendLog("[预览] 本机体检完成")
      return
    }
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, out) = runPythonCLI(self.cliScriptPath, ["preflight", "--json"])
      DispatchQueue.main.async {
        if rc == 0, let data = out.data(using: .utf8),
          let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
          let host = obj["host"] as? [String: Any],
          let disk = obj["disk"] as? [String: Any]
        {
          let model = host["model"] as? String ?? "?"
          let ver = host["macos_version"] as? String ?? "?"
          let ok = (obj["ok"] as? Bool) ?? false
          self.preflightSummary.stringValue = "\(model) · macOS \(ver) · \(ok ? "符合 J316s 目标" : "非 MacBookPro18,1")"
          var lines: [String] = []
          lines.append("物理磁盘: \(disk["phys_disk"] ?? "?") (\(formatGiB((disk["total_bytes"] as? Double) ?? 0)))")
          lines.append("主 APFS 容器: \(disk["main_apfs_id"] ?? "?") (\(formatGiB((disk["main_apfs_bytes"] as? Double) ?? 0)))")
          lines.append("APFS 硬最小值: \(formatGiB((disk["min_bytes"] as? Double) ?? 0))")
          lines.append("APFS 推荐最小值: \(formatGiB((disk["rec_min_bytes"] as? Double) ?? 0))")
          lines.append("")
          lines.append("当前内部分区:")
          for p in (disk["partitions"] as? [[String: Any]]) ?? [] {
            let pid = p["id"] as? String ?? "?"
            let content = p["content"] as? String ?? "?"
            let name = p["name"] as? String ?? ""
            let sz = formatGiB((p["size"] as? Double) ?? 0)
            lines.append("  - \(pid)  \(content)  \(name)  (\(sz))")
          }
          self.preflightDetail.string = lines.joined(separator: "\n")
          self.appendLog("本机体检完成：\(model) macOS \(ver)")
        } else {
          self.preflightSummary.stringValue = "体检失败"
          self.preflightDetail.string = out
          self.appendLog("体检失败：\(out)")
        }
      }
    }
  }

  // MARK: - Tab 1: Install
  private func buildInstallPage() -> NSView {
    let v = NSView(frame: pageContainer.bounds)

    func addRow(label: String, y: CGFloat, browseAction: Selector) -> NSTextField {
      let l = NSTextField(labelWithString: label)
      l.frame = NSRect(x: 0, y: y + 4, width: 170, height: 20)
      v.addSubview(l)
      let tf = NSTextField(frame: NSRect(x: 176, y: y, width: 590, height: 26))
      v.addSubview(tf)
      let btn = NSButton(title: "选择…", target: self, action: browseAction)
      btn.bezelStyle = .rounded
      btn.frame = NSRect(x: 774, y: y - 2, width: 98, height: 30)
      v.addSubview(btn)
      return tf
    }

    isoField = addRow(label: "Windows 11 ISO / WIM:", y: 386, browseAction: #selector(pickIso))
    bundleField = addRow(label: "离线 Bundle 目录:", y: 350, browseAction: #selector(pickBundle))
    stubField = addRow(label: "stub 卷挂载点 (可选):", y: 314, browseAction: #selector(pickStub))

    let sTitle = NSTextField(labelWithString: "Windows 预留总容量:")
    sTitle.frame = NSRect(x: 0, y: 274, width: 170, height: 20)
    v.addSubview(sTitle)

    sizeSlider = NSSlider(value: 64, minValue: 48, maxValue: 256, target: self, action: #selector(sliderChanged))
    sizeSlider.frame = NSRect(x: 176, y: 272, width: 490, height: 22)
    v.addSubview(sizeSlider)

    sizeLabel = NSTextField(labelWithString: "64 GiB（含 WINESP/WINSRC）")
    sizeLabel.frame = NSRect(x: 676, y: 274, width: 196, height: 20)
    v.addSubview(sizeLabel)

    extractFwCheckbox = NSButton(checkboxWithTitle: "自动提取本机固件与标定（BCM4387 / ISP / ALS）", target: nil, action: nil)
    extractFwCheckbox.state = .on
    extractFwCheckbox.frame = NSRect(x: 0, y: 238, width: 400, height: 22)
    v.addSubview(extractFwCheckbox)

    stageRecoveryCheckbox = NSButton(checkboxWithTitle: "写入 1TR 原生 AppKit 引导器 (.IAPhysicalMedia)", target: nil, action: nil)
    stageRecoveryCheckbox.state = .on
    stageRecoveryCheckbox.frame = NSRect(x: 416, y: 238, width: 440, height: 22)
    v.addSubview(stageRecoveryCheckbox)

    let planBtn = NSButton(title: "预览分区方案 (Dry-Run)", target: self, action: #selector(previewPlan))
    planBtn.bezelStyle = .rounded
    planBtn.frame = NSRect(x: 0, y: 196, width: 220, height: 32)
    v.addSubview(planBtn)

    let applyBtn = NSButton(title: "开始安装（需要管理员密码）", target: self, action: #selector(startInstall))
    applyBtn.bezelStyle = .rounded
    applyBtn.frame = NSRect(x: 236, y: 196, width: 240, height: 32)
    v.addSubview(applyBtn)

    let (sc, tv) = makeTextArea(frame: NSRect(x: 0, y: 54, width: 872, height: 132))
    installPlanView = tv
    v.addSubview(sc)

    guidanceLabel = NSTextField(wrappingLabelWithString: "安装准备完成后：① 完全关机 → ② 长按电源键进入 1TR 启动选项 → ③ 选择目标卷后自动弹出「Aurora J316s 引导安装器」，输一次密码即可自动完成。")
    guidanceLabel.font = NSFont.systemFont(ofSize: 12)
    guidanceLabel.textColor = NSColor.secondaryLabelColor
    guidanceLabel.frame = NSRect(x: 0, y: 8, width: 872, height: 38)
    v.addSubview(guidanceLabel)

    return v
  }

  private func choosePath(directories: Bool) -> String? {
    let panel = NSOpenPanel()
    panel.canChooseDirectories = directories
    panel.canChooseFiles = !directories
    panel.allowsMultipleSelection = false
    return panel.runModal() == .OK ? panel.url?.path : nil
  }

  @objc private func pickIso() { if let p = choosePath(directories: false) { isoField.stringValue = p } }
  @objc private func pickBundle() { if let p = choosePath(directories: true) { bundleField.stringValue = p; fwVerifyBundleField.stringValue = p } }
  @objc private func pickStub() { if let p = choosePath(directories: true) { stubField.stringValue = p } }
  @objc private func sliderChanged() {
    let gb = Int(sizeSlider.doubleValue.rounded())
    sizeLabel.stringValue = "\(gb) GiB（含 WINESP/WINSRC）"
  }

  @objc private func previewPlan() {
    let totalMb = Int(sizeSlider.doubleValue.rounded()) * 1024
    if isPreview {
      installPlanView.string = """
        [预览模式 · Dry-Run 分区方案]
        主 macOS (disk0s2): 439.4 GB -> \(439 - Int(sizeSlider.doubleValue)) GB
        WINESP (FAT32, 含独立 WinPE): 1024 MiB
        WINDOWS (ExFAT -> WinPE 转 NTFS): \(Int(sizeSlider.doubleValue) - 10) GiB
        WINSRC (ExFAT 暂存): 9216 MiB
        受保护分区: disk0s1 (ISC), disk0s6 (Recovery) 不会修改
        """
      appendLog("[预览] 已生成分区方案预览")
      return
    }
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, out) = runPythonCLI(self.cliScriptPath, [
        "plan", "--standalone-winpe", "--windows-total-mb", "\(totalMb)", "--json"
      ])
      DispatchQueue.main.async {
        self.installPlanView.string = out
        self.appendLog("分区方案预览退出码: \(rc)")
      }
    }
  }

  @objc private func startInstall() {
    let iso = isoField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
    let bundle = bundleField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
    if isPreview {
      installPlanView.string = "[预览模式] 不会修改磁盘或调用提权命令。"
      appendLog("[预览] 已拦截写入安装请求")
      return
    }
    guard !iso.isEmpty, !bundle.isEmpty else {
      appendLog("请先选择 Windows 11 ISO/WIM 与离线 Bundle 目录。")
      return
    }
    let alert = NSAlert()
    alert.messageText = "确认开始准备 Windows 11 分区与安装环境？"
    alert.informativeText = "即将执行缩容分区与写入 WINESP/WINDOWS/WINSRC，绝对不会触碰 Apple_APFS_ISC 与 Apple_APFS_Recovery。"
    alert.addButton(withTitle: "继续")
    alert.addButton(withTitle: "取消")
    guard alert.runModal() == .alertFirstButtonReturn else { return }

    let totalMb = Int(sizeSlider.doubleValue.rounded()) * 1024
    var cmd = "/usr/bin/python3 \(shellQuote(cliScriptPath)) apply --bundle-dir \(shellQuote(bundle)) --iso \(shellQuote(iso)) --windows-total-mb \(totalMb) --yes-i-understand"
    let stub = stubField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
    if stageRecoveryCheckbox.state == .on && !stub.isEmpty {
      cmd += " --stub-volume \(shellQuote(stub))"
    }
    appendLog("发起提权安装命令…")
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, out) = runPrivilegedViaOsascript(cmd)
      DispatchQueue.main.async {
        self.installPlanView.string = out
        self.appendLog(rc == 0 ? "安装准备完成！请按下方提示进入 1TR Recovery。" : "安装准备失败 (exit \(rc))")
      }
    }
  }

  // MARK: - Tab 2: Firmware & Verify
  private func buildFirmwarePage() -> NSView {
    let v = NSView(frame: pageContainer.bounds)

    let l1 = NSTextField(labelWithString: "固件提取输出目录:")
    l1.frame = NSRect(x: 0, y: 390, width: 150, height: 20)
    v.addSubview(l1)
    fwOutField = NSTextField(frame: NSRect(x: 156, y: 386, width: 460, height: 26))
    fwOutField.stringValue = "/tmp/j316s-extracted-fw"
    v.addSubview(fwOutField)
    let p1 = NSButton(title: "选择…", target: self, action: #selector(pickFwOut))
    p1.bezelStyle = .rounded
    p1.frame = NSRect(x: 624, y: 384, width: 92, height: 30)
    v.addSubview(p1)
    let exBtn = NSButton(title: "提取本机固件", target: self, action: #selector(runExtractFw))
    exBtn.bezelStyle = .rounded
    exBtn.frame = NSRect(x: 724, y: 384, width: 148, height: 30)
    v.addSubview(exBtn)

    let l2 = NSTextField(labelWithString: "待校验 Bundle 目录:")
    l2.frame = NSRect(x: 0, y: 344, width: 150, height: 20)
    v.addSubview(l2)
    fwVerifyBundleField = NSTextField(frame: NSRect(x: 156, y: 340, width: 460, height: 26))
    v.addSubview(fwVerifyBundleField)
    let p2 = NSButton(title: "选择…", target: self, action: #selector(pickVerifyBundle))
    p2.bezelStyle = .rounded
    p2.frame = NSRect(x: 624, y: 338, width: 92, height: 30)
    v.addSubview(p2)
    let vfBtn = NSButton(title: "校验 SHA256/私钥", target: self, action: #selector(runVerifyBundle))
    vfBtn.bezelStyle = .rounded
    vfBtn.frame = NSRect(x: 724, y: 338, width: 148, height: 30)
    v.addSubview(vfBtn)

    let (sc, tv) = makeTextArea(frame: NSRect(x: 0, y: 12, width: 872, height: 312))
    fwResultView = tv
    v.addSubview(sc)
    return v
  }

  @objc private func pickFwOut() { if let p = choosePath(directories: true) { fwOutField.stringValue = p } }
  @objc private func pickVerifyBundle() { if let p = choosePath(directories: true) { fwVerifyBundleField.stringValue = p } }

  @objc private func runExtractFw() {
    let out = fwOutField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
    if isPreview {
      fwResultView.string = "[预览模式] 模拟提取：BCM4387 (9 文件) + isp_1921_01XX.dat (44352 B) + aop-als-cal.bin (193 B)"
      appendLog("[预览] 固件提取模拟完成")
      return
    }
    guard !out.isEmpty else { return }
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, txt) = runPythonCLI(self.cliScriptPath, ["extract-firmware", "--out", out, "--json"])
      DispatchQueue.main.async {
        self.fwResultView.string = txt
        self.appendLog("固件提取完成 (exit \(rc))")
      }
    }
  }

  @objc private func runVerifyBundle() {
    let b = fwVerifyBundleField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
    if isPreview {
      fwResultView.string = "[预览模式] 离线 Bundle 校验通过：0 个 .pfx/.key 泄漏，15+ 驱动完整。"
      appendLog("[预览] Bundle 校验模拟完成")
      return
    }
    guard !b.isEmpty else { return }
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, txt) = runPythonCLI(self.cliScriptPath, ["verify-bundle", "--bundle-dir", b, "--json"])
      DispatchQueue.main.async {
        self.fwResultView.string = txt
        self.appendLog("Bundle 校验完成 (exit \(rc))")
      }
    }
  }

  // MARK: - Tab 3: Uninstall
  private func buildUninstallPage() -> NSView {
    let v = NSView(frame: pageContainer.bounds)

    let scanBtn = NSButton(title: "扫描并预览卸载计划 (Dry-Run)", target: self, action: #selector(runUninstallDryRun))
    scanBtn.bezelStyle = .rounded
    scanBtn.frame = NSRect(x: 0, y: 386, width: 250, height: 30)
    v.addSubview(scanBtn)

    let (sc, tv) = makeTextArea(frame: NSRect(x: 0, y: 102, width: 872, height: 274))
    uninstallView = tv
    v.addSubview(sc)

    uninstallCheck = NSButton(checkboxWithTitle: "我已核对上方计划，确认保留 Macintosh HD / ISC / Recovery", target: self, action: #selector(updateUninstallButton))
    uninstallCheck.frame = NSRect(x: 0, y: 66, width: 520, height: 22)
    v.addSubview(uninstallCheck)

    let phLabel = NSTextField(labelWithString: "请输入「\(requiredPhrase)」解锁卸载：")
    phLabel.frame = NSRect(x: 0, y: 24, width: 290, height: 22)
    v.addSubview(phLabel)

    uninstallPhraseField = NSTextField(frame: NSRect(x: 294, y: 20, width: 320, height: 26))
    uninstallPhraseField.target = self
    uninstallPhraseField.action = #selector(updateUninstallButton)
    NotificationCenter.default.addObserver(
      self,
      selector: #selector(updateUninstallButton),
      name: NSControl.textDidChangeNotification,
      object: uninstallPhraseField
    )
    v.addSubview(uninstallPhraseField)

    uninstallApplyButton = NSButton(title: "执行无损卸载并回收空间", target: self, action: #selector(runUninstallApply))
    uninstallApplyButton.bezelStyle = .rounded
    uninstallApplyButton.isEnabled = false
    uninstallApplyButton.frame = NSRect(x: 636, y: 18, width: 236, height: 32)
    v.addSubview(uninstallApplyButton)

    return v
  }

  @objc private func updateUninstallButton() {
    let ok = uninstallDryRunPassed
      && uninstallCheck.state == .on
      && uninstallPhraseField.stringValue == requiredPhrase
    uninstallApplyButton.isEnabled = ok
  }

  @objc private func runUninstallDryRun() {
    if isPreview {
      uninstallDryRunPassed = true
      uninstallView.string = """
        === [预览模式] J316s 无损卸载与空间回收计划 ===
        [保护] disk0s1  Apple_APFS_ISC       (绝不触碰)
        [保护] disk0s2  Macintosh HD         (无损扩容回收)
        [保护] disk0s6  Apple_APFS_Recovery  (绝不触碰)
        [删除] disk0s3  stub APFS 容器       (2.5 GB)
        [删除] disk0s4  WINESP               (535.8 MB)
        [删除] disk0s5  WINDOWS              (51.5 GB)
        命令序列:
          1. bless --setBoot --mount /
          2. diskutil apfs deleteContainer disk2
          3. diskutil unmount force disk0s5 && diskutil eraseVolume free none disk0s5
          4. diskutil unmount force disk0s4 && diskutil eraseVolume free none disk0s4
          5. diskutil apfs resizeContainer disk0s2 0
        """
      updateUninstallButton()
      appendLog("[预览] 卸载计划 Dry-Run 完成")
      return
    }
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, out) = runPythonCLI(self.cliScriptPath, ["uninstall", "--dry-run"])
      DispatchQueue.main.async {
        self.uninstallView.string = out
        self.uninstallDryRunPassed = (rc == 0)
        self.updateUninstallButton()
        self.appendLog("卸载 Dry-Run 完成 (exit \(rc))")
      }
    }
  }

  @objc private func runUninstallApply() {
    if isPreview {
      appendLog("[预览模式] 已拦截真实卸载执行。")
      return
    }
    guard uninstallApplyButton.isEnabled else { return }
    let cmd = "/usr/bin/python3 \(shellQuote(cliScriptPath)) uninstall --apply --yes-i-understand --confirm-phrase \(shellQuote(requiredPhrase))"
    appendLog("发起提权无损卸载…")
    DispatchQueue.global(qos: .userInitiated).async {
      let (rc, out) = runPrivilegedViaOsascript(cmd)
      DispatchQueue.main.async {
        self.uninstallView.string = out
        self.appendLog(rc == 0 ? "无损卸载与空间回收完成！" : "卸载失败 (exit \(rc))")
      }
    }
  }

  @objc private func tabChanged() {
    let idx = navControl.selectedSegment
    for (i, p) in pages.enumerated() {
      p.isHidden = (i != idx)
    }
  }
}

@main
enum InstallerGuiMain {
  static func main() {
    let args = CommandLine.arguments
    if args.contains("--build-mode") {
      print("gui")
      exit(0)
    }
    let preview = args.contains("--preview")
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    let delegate = InstallerGuiController(preview: preview)
    app.delegate = delegate
    app.run()
  }
}
