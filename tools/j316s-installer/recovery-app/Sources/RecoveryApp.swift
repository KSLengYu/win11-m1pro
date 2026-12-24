// SPDX-License-Identifier: MIT
import AppKit
import Foundation

// Pure programmatic AppKit 1TR recovery app.
// No SwiftUI, Combine, CryptoKit, CryptoTokenKit, or Swift AppKit overlay-only calls.

private func runCapture(_ launchPath: String, _ args: [String]) -> (Int32, String) {
  let proc = Process()
  proc.executableURL = URL(fileURLWithPath: launchPath)
  proc.arguments = args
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
  let text = String(data: data, encoding: .utf8) ?? ""
  return (proc.terminationStatus, text)
}

private func runAuthorized(
  _ executable: String,
  _ args: [String],
  username: String,
  password: String,
  log: @escaping (String) -> Void
) -> (Int32, String) {
  var lastOut = ""
  final class Box {
    var text = ""
    let onChunk: (String) -> Void
    init(_ fn: @escaping (String) -> Void) { self.onChunk = fn }
  }
  let box = Box { txt in
    lastOut = txt
    log(txt)
  }
  let ctx = Unmanaged.passRetained(box).toOpaque()
  defer { Unmanaged<Box>.fromOpaque(ctx).release() }

  let fullArgs = [executable] + args
  let cArgs = fullArgs.map { strdup($0) } + [nil]
  defer {
    for ptr in cArgs {
      if let p = ptr { free(p) }
    }
  }
  let rc = executable.withCString { execPtr in
    username.withCString { userPtr in
      password.withCString { passPtr in
        aurora_j316s_auth_run(execPtr, cArgs, userPtr, passPtr, { textPtr, rawCtx in
          guard let textPtr = textPtr, let rawCtx = rawCtx else { return }
          let b = Unmanaged<Box>.fromOpaque(rawCtx).takeUnretainedValue()
          b.onChunk(String(cString: textPtr))
        }, ctx)
      }
    }
  }
  return (rc, lastOut)
}

private func currentMachineSummary() -> String {
  let (_, model) = runCapture("/usr/sbin/sysctl", ["-n", "hw.model"])
  let (_, ver) = runCapture("/usr/bin/sw_vers", ["-productVersion"])
  let m = model.trimmingCharacters(in: .whitespacesAndNewlines)
  let v = ver.trimmingCharacters(in: .whitespacesAndNewlines)
  return "\(m.isEmpty ? "MacBookPro18,1" : m) · macOS \(v.isEmpty ? "?" : v)"
}

private func containingStubVolume() -> URL {
  // App resides at <stub>/Aurora J316s 引导安装器.app
  return Bundle.main.bundleURL.deletingLastPathComponent()
}

private func parsePlistDict(_ text: String) -> [String: Any]? {
  guard let data = text.data(using: .utf8) else { return nil }
  return (try? PropertyListSerialization.propertyList(from: data, format: nil)) as? [String: Any]
}

final class RecoveryAppController: NSObject, NSApplicationDelegate, NSTextFieldDelegate {
  private let isPreview: Bool
  private let previewFail: Bool
  private var window: NSWindow!
  private var stepLabels: [NSTextField] = []
  private var statusLabel: NSTextField!
  private var detailLabel: NSTextField!
  private var ownerLabel: NSTextField!
  private var passwordField: NSSecureTextField!
  private var actionButton: NSButton!
  private var secondaryButton: NSButton!
  private var spinner: NSProgressIndicator!
  private var logScroll: NSScrollView!
  private var logTextView: NSTextView!
  private var toggleLogButton: NSButton!

  private var loadedConfig: RecoveryInstallConfig?
  private var resolvedOwner: RecoveryOwner?
  private var stubVolumeURL: URL = containingStubVolume()
  private var stage1URL: URL?
  private var currentStep: Int = 0
  private var enrollmentDone = false
  private var logExpanded = false
  private var autoRebootSeconds = 5
  private var rebootTimer: Timer?
  private var busy = false

  init(preview: Bool, previewFail: Bool) {
    self.isPreview = preview
    self.previewFail = previewFail
    super.init()
  }

  func applicationDidFinishLaunching(_ notification: Notification) {
    buildMenu()
    buildWindow()
    window.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)
    beginEnvironmentCheck()
  }

  func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
    return true
  }

  private func buildMenu() {
    let mainMenu = NSMenu()
    let appItem = NSMenuItem()
    let appMenu = NSMenu()
    appMenu.addItem(withTitle: "退出 Aurora J316s 引导安装器", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
    appItem.submenu = appMenu
    mainMenu.addItem(appItem)
    NSApp.mainMenu = mainMenu
  }

  private func buildWindow() {
    let rect = NSRect(x: 0, y: 0, width: 800, height: 580)
    window = NSWindow(
      contentRect: rect,
      styleMask: [.titled, .closable, .miniaturizable],
      backing: .buffered,
      defer: false
    )
    window.title = isPreview ? "Aurora J316s 引导安装器（本地预览模式）" : "Aurora J316s 引导安装器"
    window.center()
    window.isReleasedWhenClosed = false

    let root = NSView(frame: rect)
    root.wantsLayer = true
    root.layer?.backgroundColor = NSColor.windowBackgroundColor.cgColor
    window.contentView = root

    let title = NSTextField(labelWithString: "Aurora J316s 引导安装器")
    title.font = NSFont.systemFont(ofSize: 22, weight: .semibold)
    title.textColor = NSColor.labelColor
    title.frame = NSRect(x: 36, y: 520, width: 460, height: 30)
    root.addSubview(title)

    let badge = NSTextField(labelWithString: currentMachineSummary())
    badge.font = NSFont.systemFont(ofSize: 12, weight: .regular)
    badge.textColor = NSColor.secondaryLabelColor
    badge.alignment = .right
    badge.frame = NSRect(x: 490, y: 526, width: 274, height: 20)
    root.addSubview(badge)

    if isPreview {
      let pv = NSTextField(labelWithString: "预览模式 · 不会执行 bputil / kmutil 或重启")
      pv.font = NSFont.systemFont(ofSize: 12, weight: .medium)
      pv.textColor = NSColor.systemOrange
      pv.frame = NSRect(x: 36, y: 496, width: 420, height: 18)
      root.addSubview(pv)
    }

    // 4-step bar
    let stepNames = ["1. 环境检查", "2. 身份验证", "3. 写入引导", "4. 重启进入 Windows"]
    let stepWidth: CGFloat = 176
    for (idx, name) in stepNames.enumerated() {
      let lbl = NSTextField(labelWithString: name)
      lbl.font = NSFont.systemFont(ofSize: 12, weight: .medium)
      lbl.alignment = .center
      lbl.wantsLayer = true
      lbl.layer?.cornerRadius = 6
      lbl.frame = NSRect(x: 36 + CGFloat(idx) * (stepWidth + 8), y: 454, width: stepWidth, height: 28)
      root.addSubview(lbl)
      stepLabels.append(lbl)
    }

    // Center card
    let card = NSView(frame: NSRect(x: 36, y: 204, width: 728, height: 230))
    card.wantsLayer = true
    card.layer?.cornerRadius = 10
    card.layer?.borderWidth = 1
    card.layer?.borderColor = NSColor.separatorColor.cgColor
    card.layer?.backgroundColor = NSColor.controlBackgroundColor.cgColor
    root.addSubview(card)

    statusLabel = NSTextField(labelWithString: "正在检查 1TR 恢复环境与启动镜像…")
    statusLabel.font = NSFont.systemFont(ofSize: 17, weight: .semibold)
    statusLabel.textColor = NSColor.labelColor
    statusLabel.frame = NSRect(x: 24, y: 176, width: 640, height: 28)
    card.addSubview(statusLabel)

    spinner = NSProgressIndicator(frame: NSRect(x: 680, y: 178, width: 22, height: 22))
    spinner.style = .spinning
    spinner.controlSize = .small
    spinner.isDisplayedWhenStopped = false
    card.addSubview(spinner)

    detailLabel = NSTextField(wrappingLabelWithString: "无需打开终端，本程序将自动验证配对状态、写入 permissive 策略并注册 Aurora Stage 1 引导。")
    detailLabel.font = NSFont.systemFont(ofSize: 13)
    detailLabel.textColor = NSColor.secondaryLabelColor
    detailLabel.frame = NSRect(x: 24, y: 122, width: 680, height: 44)
    card.addSubview(detailLabel)

    ownerLabel = NSTextField(labelWithString: "授权账户：检测中…")
    ownerLabel.font = NSFont.systemFont(ofSize: 13, weight: .medium)
    ownerLabel.textColor = NSColor.labelColor
    ownerLabel.frame = NSRect(x: 24, y: 84, width: 320, height: 22)
    card.addSubview(ownerLabel)

    let pwHint = NSTextField(labelWithString: "macOS 管理员密码：")
    pwHint.font = NSFont.systemFont(ofSize: 13)
    pwHint.frame = NSRect(x: 24, y: 40, width: 136, height: 22)
    card.addSubview(pwHint)

    passwordField = NSSecureTextField(frame: NSRect(x: 164, y: 36, width: 360, height: 28))
    passwordField.placeholderString = "输入一次密码即可自动完成全部步骤"
    passwordField.delegate = self
    passwordField.isEnabled = false
    card.addSubview(passwordField)

    actionButton = NSButton(title: "开始写入引导", target: self, action: #selector(primaryPressed))
    actionButton.bezelStyle = .rounded
    actionButton.keyEquivalent = "\r"
    actionButton.isEnabled = false
    actionButton.frame = NSRect(x: 546, y: 34, width: 158, height: 32)
    card.addSubview(actionButton)

    secondaryButton = NSButton(title: "取消自动重启", target: self, action: #selector(secondaryPressed))
    secondaryButton.bezelStyle = .rounded
    secondaryButton.isHidden = true
    secondaryButton.frame = NSRect(x: 380, y: 14, width: 150, height: 28)
    card.addSubview(secondaryButton)

    toggleLogButton = NSButton(title: "▸ 展开详细日志", target: self, action: #selector(toggleLog))
    toggleLogButton.bezelStyle = .inline
    toggleLogButton.frame = NSRect(x: 36, y: 168, width: 160, height: 22)
    root.addSubview(toggleLogButton)

    logScroll = NSScrollView(frame: NSRect(x: 36, y: 24, width: 728, height: 138))
    logScroll.hasVerticalScroller = true
    logScroll.borderType = .bezelBorder
    logScroll.isHidden = true
    logTextView = NSTextView(frame: logScroll.bounds)
    logTextView.isEditable = false
    logTextView.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
    logTextView.textColor = NSColor.textColor
    logTextView.backgroundColor = NSColor.textBackgroundColor
    logScroll.documentView = logTextView
    root.addSubview(logScroll)

    updateStepBar(0)
  }

  private func updateStepBar(_ step: Int) {
    currentStep = step
    for (idx, lbl) in stepLabels.enumerated() {
      if idx < step {
        lbl.layer?.backgroundColor = NSColor.systemGreen.withAlphaComponent(0.22).cgColor
        lbl.textColor = NSColor.systemGreen
      } else if idx == step {
        lbl.layer?.backgroundColor = NSColor.controlAccentColor.withAlphaComponent(0.22).cgColor
        lbl.textColor = NSColor.controlAccentColor
      } else {
        lbl.layer?.backgroundColor = NSColor.quaternaryLabelColor.withAlphaComponent(0.12).cgColor
        lbl.textColor = NSColor.secondaryLabelColor
      }
    }
  }

  private func appendLog(_ message: String) {
    DispatchQueue.main.async {
      let existing = self.logTextView.string
      let line = message.hasSuffix("\n") ? message : (message + "\n")
      self.logTextView.string = existing + line
      self.logTextView.scrollToEndOfDocument(nil)
    }
  }

  @objc private func toggleLog() {
    logExpanded.toggle()
    logScroll.isHidden = !logExpanded
    toggleLogButton.title = logExpanded ? "▾ 收起详细日志" : "▸ 展开详细日志"
  }

  private func beginEnvironmentCheck() {
    busy = true
    spinner.startAnimation(nil)
    updateStepBar(0)
    if isPreview {
      appendLog("[预览] 跳过真实 diskutil / bputil / kmutil 环境检查")
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) {
        self.spinner.stopAnimation(nil)
        self.busy = false
        if self.previewFail {
          self.showError("模拟错误：当前不是配对的 1TR 恢复环境（--preview-fail）")
          return
        }
        self.resolvedOwner = RecoveryOwner(username: "lee", uuid: UUID())
        self.ownerLabel.stringValue = "授权账户：lee（预览模拟）"
        self.statusLabel.stringValue = "环境检查通过，请输入管理员密码"
        self.detailLabel.stringValue = "预览模式下输入任意非空密码即可演示：bputil -nc → kmutil configure-boot → 删除 .IAPhysicalMedia → 重启。"
        self.passwordField.isEnabled = true
        self.actionButton.isEnabled = true
        self.updateStepBar(1)
        self.window.makeFirstResponder(self.passwordField)
      }
      return
    }

    DispatchQueue.global(qos: .userInitiated).async {
      do {
        let cfgURL = self.stubVolumeURL.appendingPathComponent("Aurora/Recovery/InstallData/install-config.json")
        self.appendLog("读取配置：\(cfgURL.path)")
        let cfg = try RecoveryInstallConfig.load(from: cfgURL)
        self.loadedConfig = cfg

        let s1URL = self.stubVolumeURL.appendingPathComponent(cfg.stage1RelPath)
        let s1Data = try Data(contentsOf: s1URL)
        let s1Sha = RecoveryDigest.sha256Hex(of: s1Data)
        guard s1Sha == cfg.stage1SHA256 else {
          throw RecoveryCoreError.stage1Invalid("Stage 1 SHA-256 不匹配：实际 \(s1Sha)")
        }
        self.stage1URL = s1URL
        self.appendLog("Stage 1 SHA-256 校验通过：\(s1Sha.prefix(16))...")

        let (insRc, insOut) = runCapture("/usr/bin/kmutil", ["inspect", "-z", "-B", s1URL.path, "--show-mach-boot-properties"])
        guard insRc == 0, Stage1Inspector.isKcbzZero(inspectOutput: insOut) else {
          throw RecoveryCoreError.stage1Invalid("kmutil inspect 未确认 kcbz == 0，拒绝写入。")
        }
        self.appendLog("kmutil inspect 校验通过（kcbz = 0）")

        let isRoot = (geteuid() == 0)
        let (bpRc, bpOut) = runCapture("/usr/bin/bputil", ["-d", "-v", cfg.groupUUID])
        self.appendLog("bputil -d -v 退出码：\(bpRc)")
        let isRec = FileManager.default.fileExists(atPath: "/System/Library/CoreServices/SystemVersion.plist")
          && (bpOut.lowercased().contains("recoveryos"))
        if let issue = EnrollmentGate.check(isRecovery: isRec, isRoot: isRoot, bputilPolicy: bpOut) {
          throw issue
        }

        // Resolve owner from target or bound source macOS volume.
        let adminsURL = URL(fileURLWithPath: "/System/Volumes/Preboot")
          .appendingPathComponent(cfg.groupUUID)
          .appendingPathComponent("var/db/OpenDirectory/Local/Default/admin_users.plist")
        var admins: [String: Any] = [:]
        if let adata = try? Data(contentsOf: adminsURL),
          let plist = (try? PropertyListSerialization.propertyList(from: adata, format: nil)) as? [String: Any]
        {
          admins = plist
        }
        let (_, tgtUsersText) = runCapture("/usr/sbin/diskutil", ["apfs", "listUsers", cfg.systemUUID, "-plist"])
        let tgtUsers = parsePlistDict(tgtUsersText) ?? [:]

        var srcInfo: [String: Any]?
        var srcUsers: [String: Any]?
        if let boot = cfg.bootstrap {
          let (_, sInfoText) = runCapture("/usr/sbin/diskutil", ["info", "-plist", boot.sourceSystemUUID])
          let (_, sUsrText) = runCapture("/usr/sbin/diskutil", ["apfs", "listUsers", boot.sourceSystemUUID, "-plist"])
          srcInfo = parsePlistDict(sInfoText)
          srcUsers = parsePlistDict(sUsrText)
        }
        let owner = try RecoveryOwnerResolver.resolveWithBootstrap(
          admins: admins,
          targetUsers: tgtUsers,
          bootstrap: cfg.bootstrap,
          sourceInfo: srcInfo,
          sourceUsers: srcUsers
        )
        self.resolvedOwner = owner
        DispatchQueue.main.async {
          self.spinner.stopAnimation(nil)
          self.busy = false
          self.ownerLabel.stringValue = "授权账户：\(owner.username)"
          self.statusLabel.stringValue = "环境检查通过，请输入管理员密码"
          self.detailLabel.stringValue = "输一次密码后将自动执行：bputil -nc → kmutil configure-boot → 移除启动标记 → 重启进入 Windows 11。"
          self.passwordField.isEnabled = true
          self.actionButton.isEnabled = true
          self.updateStepBar(1)
          self.window.makeFirstResponder(self.passwordField)
        }
      } catch {
        self.appendLog("环境检查失败：\(error.localizedDescription)")
        DispatchQueue.main.async {
          self.spinner.stopAnimation(nil)
          self.busy = false
          self.showError(error.localizedDescription)
        }
      }
    }
  }

  private func showError(_ msg: String) {
    statusLabel.stringValue = "无法继续"
    statusLabel.textColor = NSColor.systemRed
    detailLabel.stringValue = msg
    passwordField.stringValue = ""
    passwordField.isEnabled = false
    actionButton.title = "关闭"
    actionButton.isEnabled = true
    secondaryButton.isHidden = true
    if !logExpanded { toggleLog() }
  }

  @objc private func primaryPressed() {
    if statusLabel.textColor == NSColor.systemRed {
      NSApp.terminate(nil)
      return
    }
    if enrollmentDone {
      performReboot()
      return
    }
    guard !busy else { return }
    let secret = passwordField.stringValue
    guard !secret.isEmpty else {
      statusLabel.stringValue = "请先输入管理员密码"
      return
    }
    passwordField.stringValue = ""
    passwordField.isEnabled = false
    actionButton.isEnabled = false
    busy = true
    spinner.startAnimation(nil)
    updateStepBar(2)

    if isPreview {
      statusLabel.stringValue = "正在写入引导（预览模拟）…"
      appendLog("[预览] bputil -nc -v <stub-group-uuid> (已跳过)")
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
        self.appendLog("[预览] kmutil configure-boot -c aurora-stage1-boot.macho -v <stub> (已跳过)")
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
          self.appendLog("[预览] 写入 install-receipt.json 并删除 .IAPhysicalMedia (已跳过)")
          self.finishEnrollment()
        }
      }
      return
    }

    guard let cfg = loadedConfig, let owner = resolvedOwner, let s1 = stage1URL else {
      showError("内部状态缺失，请重启本程序。")
      return
    }
    DispatchQueue.global(qos: .userInitiated).async {
      do {
        self.appendLog("步骤 1/3：执行 bputil -nc -v \(cfg.groupUUID)")
        let (_, prevBootRaw) = runCapture("/usr/sbin/bless", ["--info", "--getBoot"])
        let prevBoot = prevBootRaw.trimmingCharacters(in: .whitespacesAndNewlines)

        try RecoveryPolicyRetry.executeWithPairingRetry(
          authorize: {
            let (rc, out) = runAuthorized(
              "/usr/bin/bputil",
              ["-nc", "-v", cfg.groupUUID],
              username: owner.username,
              password: secret,
              log: { _ in }
            )
            if rc != 0 {
              let msg = rc < 0 ? String(cString: aurora_j316s_auth_error(rc)) : "exit \(rc)"
              self.appendLog("bputil 返回错误：\(msg)")
              throw PairingCommandError(status: rc, output: out)
            }
          },
          selectTarget: {
            self.appendLog("遇到 pairing 错误，临时切换默认启动卷到 \(self.stubVolumeURL.path) 重试一次…")
            let (brc, _) = runCapture("/usr/sbin/bless", ["--setBoot", "--mount", self.stubVolumeURL.path])
            if brc != 0 {
              throw RecoveryCoreError.commandFailed("bless 切换启动卷失败 (exit \(brc))")
            }
          },
          restorePrevious: {
            if !prevBoot.isEmpty {
              _ = runCapture("/usr/sbin/bless", ["--setBoot", "--device", prevBoot])
            }
          }
        )
        self.appendLog("bputil -nc 成功")

        self.appendLog("步骤 2/3：执行 kmutil configure-boot -c \(s1.lastPathComponent) -v \(self.stubVolumeURL.path)")
        let (krc, _) = runAuthorized(
          "/usr/bin/kmutil",
          ["configure-boot", "-c", s1.path, "-v", self.stubVolumeURL.path],
          username: owner.username,
          password: secret,
          log: { _ in }
        )
        if krc != 0 {
          let msg = krc < 0 ? String(cString: aurora_j316s_auth_error(krc)) : "exit \(krc)"
          throw RecoveryCoreError.commandFailed("kmutil configure-boot 失败：\(msg)")
        }
        self.appendLog("kmutil configure-boot 成功")

        self.appendLog("步骤 3/3：写入回执并移除 .IAPhysicalMedia")
        _ = runCapture("/sbin/mount", ["-u", "-w", self.stubVolumeURL.path])
        let fm = FileManager.default
        let stateDir = self.stubVolumeURL.appendingPathComponent("Aurora/Recovery/State")
        try fm.createDirectory(at: stateDir, withIntermediateDirectories: true)
        let receipt: [String: Any] = [
          "schema": 1,
          "status": "installed",
          "bootMode": cfg.bootMode,
          "stage1SHA256": cfg.stage1SHA256,
          "espUUID": cfg.espUUID,
          "timestamp": ISO8601DateFormatter().string(from: Date()),
        ]
        let rdata = try JSONSerialization.data(withJSONObject: receipt, options: [.prettyPrinted, .sortedKeys])
        try rdata.write(to: stateDir.appendingPathComponent("install-receipt.json"), options: .atomic)

        let marker = self.stubVolumeURL.appendingPathComponent(".IAPhysicalMedia")
        let disabled = self.stubVolumeURL.appendingPathComponent("IAPhysicalMedia-disabled.plist")
        if fm.fileExists(atPath: marker.path) {
          let mdata = try Data(contentsOf: marker)
          try mdata.write(to: disabled, options: .atomic)
          try fm.removeItem(at: marker)
        }
        sync()
        DispatchQueue.main.async { self.finishEnrollment() }
      } catch {
        self.appendLog("引导写入失败：\(error.localizedDescription)")
        DispatchQueue.main.async {
          self.spinner.stopAnimation(nil)
          self.busy = false
          self.showError(error.localizedDescription)
        }
      }
    }
  }

  private func finishEnrollment() {
    spinner.stopAnimation(nil)
    busy = false
    enrollmentDone = true
    updateStepBar(3)
    statusLabel.textColor = NSColor.systemGreen
    statusLabel.stringValue = "引导配置完成，即将重启进入 Windows 11"
    detailLabel.stringValue = isPreview
      ? "预览完成（倒计时结束后不会真正重启）。"
      : "所有引导策略与 Stage 1 已安全写入，系统将自动重启进入 Windows 11 安装环境。"
    actionButton.title = "立即重启"
    actionButton.isEnabled = true
    secondaryButton.isHidden = false
    autoRebootSeconds = 5
    startRebootTimer()
  }

  private func startRebootTimer() {
    rebootTimer?.invalidate()
    actionButton.title = "立即重启 (\(autoRebootSeconds)s)"
    rebootTimer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] t in
      guard let self = self else { t.invalidate(); return }
      self.autoRebootSeconds -= 1
      if self.autoRebootSeconds <= 0 {
        t.invalidate()
        self.performReboot()
      } else {
        self.actionButton.title = "立即重启 (\(self.autoRebootSeconds)s)"
      }
    }
  }

  @objc private func secondaryPressed() {
    rebootTimer?.invalidate()
    rebootTimer = nil
    secondaryButton.isHidden = true
    actionButton.title = "立即重启"
    detailLabel.stringValue = "已取消自动重启，你可以手动点击「立即重启」。"
  }

  private func performReboot() {
    rebootTimer?.invalidate()
    rebootTimer = nil
    if isPreview {
      appendLog("[预览] 已触发模拟重启（未执行 /sbin/reboot）。")
      detailLabel.stringValue = "预览结束：真实 1TR 模式下此处会执行 /sbin/reboot。"
      actionButton.isEnabled = false
      secondaryButton.isHidden = true
      return
    }
    _ = runCapture("/sbin/reboot", [])
  }
}

@main
enum RecoveryAppMain {
  static func main() {
    let args = CommandLine.arguments
    if args.contains("--build-mode") {
      #if J316S_RECOVERY_PREVIEW
      print("preview")
      #else
      print("recovery")
      #endif
      exit(0)
    }

    #if J316S_RECOVERY_PREVIEW
    let preview = args.contains("--preview") || args.contains("--preview-fail")
    let previewFail = args.contains("--preview-fail")
    #else
    let preview = false
    let previewFail = false
    #endif

    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    let delegate = RecoveryAppController(preview: preview, previewFail: previewFail)
    app.delegate = delegate
    app.run()
  }
}
