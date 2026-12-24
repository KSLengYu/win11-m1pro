// SPDX-License-Identifier: MIT
import CommonCrypto
import Foundation

struct BootstrapBinding: Decodable, Equatable {
  let mode: String
  let sourceSystemUUID: String
  let sourceGroupUUID: String
  let ownerUUIDs: [String]

  func validate() throws {
    guard mode == "source-volume-owner", !ownerUUIDs.isEmpty, ownerUUIDs.count <= 32,
      Set(ownerUUIDs).count == ownerUUIDs.count
    else { throw RecoveryCoreError.invalidConfig("bootstrap owner 列表无效") }
    for raw in [sourceSystemUUID, sourceGroupUUID] + ownerUUIDs {
      guard let u = UUID(uuidString: raw), u.uuidString == raw.uppercased(),
        raw != "00000000-0000-0000-0000-000000000000"
      else { throw RecoveryCoreError.invalidConfig("bootstrap UUID 无效：\(raw)") }
    }
  }
}

struct RecoveryInstallConfig: Decodable, Equatable {
  let schema: String
  let volumeName: String
  let systemUUID: String
  let groupUUID: String
  let prebootUUID: String
  let espUUID: String
  let bootMode: String
  let stage1RelPath: String
  let stage1SHA256: String
  let stage2RelPath: String
  let bootstrap: BootstrapBinding?

  static let expectedSchema = "aurora.j316s.recovery.v1"

  func validate() throws {
    guard schema == Self.expectedSchema else {
      throw RecoveryCoreError.invalidConfig("不支持的配置 schema：\(schema)")
    }
    guard bootMode == "macho-standard" else {
      throw RecoveryCoreError.invalidConfig("J316s (M1 Pro) 仅支持 macho-standard 引导模式，收到：\(bootMode)")
    }
    for (label, raw) in [
      ("systemUUID", systemUUID),
      ("groupUUID", groupUUID),
      ("prebootUUID", prebootUUID),
      ("espUUID", espUUID),
    ] {
      guard let u = UUID(uuidString: raw), u.uuidString == raw.uppercased(),
        raw != "00000000-0000-0000-0000-000000000000"
      else { throw RecoveryCoreError.invalidConfig("\(label) 格式无效：\(raw)") }
    }
    guard stage1SHA256.count == 64,
      stage1SHA256.allSatisfy({ ("0"..."9").contains($0) || ("a"..."f").contains($0) })
    else { throw RecoveryCoreError.invalidConfig("stage1SHA256 必须是 64 位小写十六进制") }
    guard !stage1RelPath.isEmpty, !stage1RelPath.hasPrefix("/"), !stage1RelPath.contains("..") else {
      throw RecoveryCoreError.invalidConfig("stage1RelPath 不安全：\(stage1RelPath)")
    }
    try bootstrap?.validate()
  }

  static func load(from url: URL) throws -> RecoveryInstallConfig {
    let data = try Data(contentsOf: url)
    let cfg = try JSONDecoder().decode(RecoveryInstallConfig.self, from: data)
    try cfg.validate()
    return cfg
  }
}

enum RecoveryCoreError: Error, LocalizedError, Equatable {
  case invalidConfig(String)
  case gateRejected(String)
  case ownerNotFound(String)
  case stage1Invalid(String)
  case commandFailed(String)

  var errorDescription: String? {
    switch self {
    case .invalidConfig(let m), .gateRejected(let m), .ownerNotFound(let m),
      .stage1Invalid(let m), .commandFailed(let m):
      return m
    }
  }
}

enum RecoveryDigest {
  static func sha256Hex(of data: Data) -> String {
    var digest = [UInt8](repeating: 0, count: Int(CC_SHA256_DIGEST_LENGTH))
    data.withUnsafeBytes { raw in
      _ = CC_SHA256(raw.baseAddress, CC_LONG(raw.count), &digest)
    }
    var out = String()
    out.reserveCapacity(digest.count * 2)
    let hex = Array("0123456789abcdef")
    for b in digest {
      out.append(hex[Int(b >> 4)])
      out.append(hex[Int(b & 0x0F)])
    }
    return out
  }
}

enum EnrollmentGateIssue: String, Error, Equatable, LocalizedError {
  case notRecovery
  case rootRequired
  case wrongPair
  case powerButtonRequired
  case cannotVerify

  var errorDescription: String? {
    switch self {
    case .notRecovery:
      return "当前不在 1TR 恢复环境。请关机后长按电源键进入启动选项，选择目标卷再继续。"
    case .rootRequired:
      return "需要在 1TR 恢复环境以 root 身份启动本引导安装器。"
    case .wrongPair:
      return "当前恢复环境未与目标启动卷配对，将自动尝试切换默认启动卷后重试。"
    case .powerButtonRequired:
      return "当前是普通 Recovery，请关机后持续长按电源键进入启动选项再打开。"
    case .cannotVerify:
      return "无法确认当前恢复环境与启动卷的配对状态。"
    }
  }
}

enum EnrollmentGate {
  static func check(isRecovery: Bool, isRoot: Bool, bputilPolicy: String?) -> EnrollmentGateIssue? {
    guard isRecovery else { return .notRecovery }
    guard isRoot else { return .rootRequired }
    guard let policy = bputilPolicy, !policy.isEmpty else { return .cannotVerify }

    let fields: [(String, String)] = policy.split(whereSeparator: { $0.isNewline }).compactMap {
      line in
      guard let colon = line.firstIndex(of: ":") else { return nil }
      let k = line[..<colon].trimmingCharacters(in: .whitespaces)
      let v = line[line.index(after: colon)...].trimmingCharacters(in: .whitespaces)
      return (k, v)
    }

    let current = fields.filter { $0.0 == "Current OS environment" }.map { $0.1.lowercased() }
    let envs = current.isEmpty
      ? fields.filter { $0.0 == "OS Type" }.map { $0.1.lowercased() }
      : current
    guard !envs.isEmpty, Set(envs).count == 1 else { return .cannotVerify }
    let env = envs[0]
    if env == "macos" { return .notRecovery }
    guard ["one true recoveryos", "ordinary recoveryos", "recoveryos"].contains(env) else {
      return .cannotVerify
    }

    let paired = fields.contains { $0.1 == "Paired" }
    let unpaired = fields.contains { $0.1 == "Unpaired" || $0.1 == "Not Paired" }
    if paired && unpaired { return .cannotVerify }
    if unpaired { return .wrongPair }
    guard paired else { return .cannotVerify }
    return env == "one true recoveryos" ? nil : .powerButtonRequired
  }
}

struct RecoveryOwner: Equatable {
  let username: String
  let uuid: UUID
}

enum RecoveryOwnerResolver {
  static func resolve(admins: [String: Any], cryptoUsers: [String: Any]) throws -> RecoveryOwner {
    let users = cryptoUsers["Users"] as? [[String: Any]] ?? []
    let owners = Set(users.compactMap { entry -> UUID? in
      guard entry["VolumeOwner"] as? Bool == true,
        let raw = entry["APFSCryptoUserUUID"] as? String
      else { return nil }
      return UUID(uuidString: raw)
    })
    let matches = admins.compactMap { name, value -> RecoveryOwner? in
      guard !name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
        !name.contains("\n"), !name.contains("\r"), !name.contains("\0"),
        let dict = value as? [String: Any],
        let raw = dict["GeneratedUID"] as? String,
        let uuid = UUID(uuidString: raw),
        owners.contains(uuid)
      else { return nil }
      return RecoveryOwner(username: name, uuid: uuid)
    }
    if matches.isEmpty {
      throw RecoveryCoreError.ownerNotFound("未找到与目标卷匹配的 APFS VolumeOwner 管理员")
    }
    if matches.count > 1 {
      throw RecoveryCoreError.ownerNotFound("检测到多个候选管理员，无法唯一确定授权账户")
    }
    return matches[0]
  }

  static func resolveWithBootstrap(
    admins: [String: Any],
    targetUsers: [String: Any],
    bootstrap: BootstrapBinding?,
    sourceInfo: [String: Any]?,
    sourceUsers: [String: Any]?,
    sourceSnapshots: Set<String> = []
  ) throws -> RecoveryOwner {
    do {
      return try resolve(admins: admins, cryptoUsers: targetUsers)
    } catch {
      guard let bootstrap = bootstrap, let srcInfo = sourceInfo, let srcUsers = sourceUsers else {
        throw error
      }
      try bootstrap.validate()
      let actualVol = (srcInfo["VolumeUUID"] as? String)?.uppercased() ?? ""
      let actualGrp = (srcInfo["APFSVolumeGroupID"] as? String)?.uppercased() ?? ""
      let volMatch = (actualVol == bootstrap.sourceSystemUUID)
        || sourceSnapshots.contains(bootstrap.sourceSystemUUID)
      guard volMatch, actualGrp == bootstrap.sourceGroupUUID else {
        throw RecoveryCoreError.ownerNotFound("来源 macOS 卷 UUID 与安装配置不匹配")
      }
      let allowed = Set(bootstrap.ownerUUIDs.map { $0.uppercased() })
      let filtered = (srcUsers["Users"] as? [[String: Any]] ?? []).filter { item in
        guard let raw = item["APFSCryptoUserUUID"] as? String else { return false }
        return allowed.contains(raw.uppercased())
      }
      return try resolve(admins: admins, cryptoUsers: ["Users": filtered])
    }
  }
}

enum Stage1Inspector {
  static func parseKcbz(from output: String) -> String? {
    for line in output.split(whereSeparator: { $0.isNewline }) {
      let s = String(line)
      if let range = s.range(of: "kcbz") {
        let tail = s[range.upperBound...]
        if let colon = tail.firstIndex(of: ":") {
          let val = tail[tail.index(after: colon)...].trimmingCharacters(in: .whitespaces)
          if !val.isEmpty { return val }
        }
      }
    }
    return nil
  }

  static func isKcbzZero(inspectOutput: String) -> Bool {
    return parseKcbz(from: inspectOutput) == "0"
  }
}

enum RecoveryPolicyRetry {
  static func isPairingFailure(status: Int32, output: String) -> Bool {
    if status == 17 { return true }
    let low = output.lowercased()
    return low.contains("pairing (17)") || low.contains("pairing error") || low.contains("not paired")
  }

  static func executeWithPairingRetry(
    authorize: () throws -> Void,
    selectTarget: () throws -> Void,
    restorePrevious: () throws -> Void
  ) throws {
    do {
      try authorize()
    } catch let err as PairingCommandError where isPairingFailure(status: err.status, output: err.output) {
      try selectTarget()
      do {
        try authorize()
      } catch {
        try? restorePrevious()
        throw error
      }
    }
  }
}

struct PairingCommandError: Error, Equatable {
  let status: Int32
  let output: String
}
