// SPDX-License-Identifier: MIT
import Foundation

private func expect(_ cond: Bool, _ msg: String) {
  if !cond {
    fputs("FAIL: \(msg)\n", stderr)
    exit(1)
  }
}

@main
enum RecoveryCoreTests {
  static func main() {
    // 1. Digest check (SHA-256 of "abc")
    let abc = "abc".data(using: .utf8)!
    expect(
      RecoveryDigest.sha256Hex(of: abc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
      "SHA-256 mismatch"
    )

    // 2. EnrollmentGate checks
    let goodPolicy = """
      Current OS environment: one true recoveryOS
      Paired state: Paired
      Kernel CTRR Status: Enabled
      """
    expect(EnrollmentGate.check(isRecovery: true, isRoot: true, bputilPolicy: goodPolicy) == nil, "good 1TR should pass")
    expect(EnrollmentGate.check(isRecovery: false, isRoot: true, bputilPolicy: goodPolicy) == .notRecovery, "non-recovery rejected")
    expect(EnrollmentGate.check(isRecovery: true, isRoot: false, bputilPolicy: goodPolicy) == .rootRequired, "non-root rejected")

    let unpairedPolicy = """
      Current OS environment: one true recoveryOS
      Paired state: Not Paired
      """
    expect(EnrollmentGate.check(isRecovery: true, isRoot: true, bputilPolicy: unpairedPolicy) == .wrongPair, "Not Paired rejected")

    let ordinaryPolicy = """
      Current OS environment: ordinary recoveryOS
      Paired state: Paired
      """
    expect(EnrollmentGate.check(isRecovery: true, isRoot: true, bputilPolicy: ordinaryPolicy) == .powerButtonRequired, "ordinary recovery rejected")

    // 3. RecoveryOwnerResolver with source-volume-owner bootstrap
    let ownerUUID = "11111111-2222-3333-4444-555555555555"
    let srcSys = "AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"
    let srcGrp = "99999999-8888-7777-6666-555555555555"
    let admins: [String: Any] = ["lee": ["GeneratedUID": ownerUUID]]
    let bootstrap = BootstrapBinding(
      mode: "source-volume-owner",
      sourceSystemUUID: srcSys,
      sourceGroupUUID: srcGrp,
      ownerUUIDs: [ownerUUID]
    )
    do {
      let owner = try RecoveryOwnerResolver.resolveWithBootstrap(
        admins: admins,
        targetUsers: ["Users": []],
        bootstrap: bootstrap,
        sourceInfo: ["VolumeUUID": srcSys, "APFSVolumeGroupID": srcGrp],
        sourceUsers: ["Users": [["APFSCryptoUserUUID": ownerUUID, "VolumeOwner": true]]]
      )
      expect(owner.username == "lee", "bootstrap owner username mismatch")
      expect(owner.uuid.uuidString == ownerUUID, "bootstrap owner UUID mismatch")
    } catch {
      expect(false, "bootstrap resolve threw: \(error)")
    }

    // Wrong source group must fail closed.
    var rejected = false
    do {
      _ = try RecoveryOwnerResolver.resolveWithBootstrap(
        admins: admins,
        targetUsers: ["Users": []],
        bootstrap: bootstrap,
        sourceInfo: ["VolumeUUID": srcSys, "APFSVolumeGroupID": "00000000-0000-0000-0000-111111111111"],
        sourceUsers: ["Users": [["APFSCryptoUserUUID": ownerUUID, "VolumeOwner": true]]]
      )
    } catch {
      rejected = true
    }
    expect(rejected, "wrong source group must fail closed")

    // 4. Stage1Inspector kcbz
    expect(Stage1Inspector.isKcbzZero(inspectOutput: "kcrz : 917504\nkcbz : 0\n"), "kcbz 0 accepted")
    expect(!Stage1Inspector.isKcbzZero(inspectOutput: "kcbz : 16384\n"), "nonzero kcbz rejected")

    // 5. Pairing-17 retry and restorePrevious rollback
    var attempts = 0
    var selected = false
    var restored = false
    do {
      try RecoveryPolicyRetry.executeWithPairingRetry(
        authorize: {
          attempts += 1
          if attempts == 1 { throw PairingCommandError(status: 17, output: "pairing (17)") }
        },
        selectTarget: { selected = true },
        restorePrevious: { restored = true }
      )
    } catch {
      expect(false, "pairing retry should succeed on attempt 2: \(error)")
    }
    expect(attempts == 2 && selected && !restored, "pairing retry state mismatch")

    var restoredOnFail = false
    var threwOnFail = false
    do {
      try RecoveryPolicyRetry.executeWithPairingRetry(
        authorize: { throw PairingCommandError(status: 17, output: "Not Paired") },
        selectTarget: {},
        restorePrevious: { restoredOnFail = true }
      )
    } catch {
      threwOnFail = true
    }
    expect(threwOnFail && restoredOnFail, "must restorePrevious on repeated pairing failure")

    print("PASS: RecoveryCoreTests (digest, gate, bootstrap owner, kcbz, pairing retry/rollback)")
  }
}
