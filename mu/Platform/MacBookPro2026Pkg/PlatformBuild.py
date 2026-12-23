# @file
# stuart settings for the MacBookPro2026 platform (J804 (MacBook Pro 14-inch, M6) Windows and M1 profiles).
#
# Everything except the platform name lives in Platform/PlatformBuildCommon.py,
# so this package gets the same override generation (PlatformPreBuild), the
# override proof and the clean-submodule check (PlatformPostBuild) as every
# other platform. The profile is chosen with BLD_*_ defines on the stuart
# command line (see Tools/build-j804-*.sh), not with a Features.py device, so
# DEVICE stays None.
#
# Copyright (c) Microsoft Corporation.
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent
##
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from PlatformBuildCommon import ApplePlatformBuilder, ApplePlatformSettings, stuart_main

from edk2toolext.environment.uefi_build import UefiBuilder
from edk2toolext.invocables.edk2_platform_build import BuildSettingsManager
from edk2toolext.invocables.edk2_pr_eval import PrEvalSettingsManager
from edk2toolext.invocables.edk2_setup import SetupSettingsManager
from edk2toolext.invocables.edk2_update import UpdateSettingsManager

PLATFORM = "MacBookPro2026"
# When invoked through Tools/mu-build j804 (NTASI_MU_DEVICE=j804), build the
# unified 4-tier image (J804BoardPkg + MacBookProFamilyPkg + T8152FamilyPkg +
# AppleSiliconFvMain.fdf.inc). When invoked through legacy
# Tools/build-j804-windows.sh (NTASI_MU_DEVICE unset), keep DEVICE=None so the
# carrier-profile BLD_*_J804_WINDOWS_* flags govern the build unchanged.
DEVICE = "j804" if os.environ.get("NTASI_MU_DEVICE") == "j804" else None


class SettingsManager(ApplePlatformSettings, UpdateSettingsManager, SetupSettingsManager,
                      PrEvalSettingsManager):
    PLATFORM = PLATFORM


class PlatformBuilder(ApplePlatformBuilder, UefiBuilder, BuildSettingsManager):
    PLATFORM = PLATFORM
    DEVICE = DEVICE

    def __init__(self):
        UefiBuilder.__init__(self)

    def SetPlatformEnv(self):
        rc = super().SetPlatformEnv()
        if self.DEVICE == "j804":
            self.env.SetValue("BLD_*_J804_UNIFIED_ACPI", "TRUE", "Unified 4-tier j804 build")
            self.env.SetValue("BLD_*_NTASI_AURA_WINDOWS", "TRUE", "Unified 4-tier j804 build")
        return rc


if __name__ == "__main__":
    stuart_main(__file__)
