/* SPDX-License-Identifier: GPL-3.0-or-later */
package com.rabehx.khush;

import java.lang.reflect.Field;

public final class AidlCodeResolver {

    private static final int IFACE_PMS      = 0;
    private static final int IFACE_PMN      = 1;
    private static final int IFACE_PERM     = 2;
    private static final int IFACE_LAUNCHER = 3;
    private static final int IFACE_AM       = 4;
    private static final int IFACE_IMM      = 5;
    private static final int IFACE_A11Y     = 6;
    private static final int IFACE_USAGE    = 7;
    private static final int IFACE_INST     = 8;
    private static final int IFACE_SHORTCUT = 9;
    private static final int IFACE_APPOPS   = 10;

    private static final int KIND_PKG_ARG0       = 1;
    private static final int KIND_UID_ARG0       = 2;
    private static final int KIND_PERM_UID       = 3;
    private static final int KIND_BULK_FLAGS     = 4;
    private static final int KIND_UID_ARRAY      = 5;
    private static final int KIND_VERPKG_STR8    = 6;
    private static final int KIND_COMPNAME_STR16 = 7;
    private static final int KIND_AUTHORITY      = 8;
    private static final int KIND_INTENT         = 9;
    private static final int KIND_INSTALLER_PKG  = 10;
    private static final int KIND_PKG_ARG1       = 11;
    private static final int KIND_BULK_REPLY     = 12;
    private static final int KIND_LAUNCHER_ACTS  = 13;
    private static final int KIND_BULK_APPS      = 14;
    private static final int KIND_PERM_PID_UID   = 15;
    private static final int KIND_AM_BROADCAST   = 16;
    private static final int KIND_CHANGED_PKGS   = 17;
    private static final int KIND_APPOPS_UID_PKG = 18;
    private static final int KIND_STR16_ARRAY    = 19;
    private static final int KIND_RESOLVE_SINGLE = 20;
    private static final int KIND_PKG_PAIR       = 21;
    private static final int KIND_UID_PAIR       = 22;
    private static final int KIND_STR16_LIST     = 23;
    private static final int KIND_PERM_PKGS_BULK = 24;
    private static final int KIND_APPOPS_OP_PKG  = 25;
    private static final int KIND_INST_SESSION   = 26;

    private static final Object[][] SPEC = {
        { "android.content.pm.IPackageManager$Stub", IFACE_PMS,
            "getPackageInfo", KIND_PKG_ARG0,
            "getApplicationInfo", KIND_PKG_ARG0,
            "getPackageUid", KIND_PKG_ARG0,
            "getPackageGids", KIND_PKG_ARG0,
            "getInstallerPackageName", KIND_INSTALLER_PKG,
            "getInstallSourceInfo", KIND_PKG_ARG0,
            "getApplicationEnabledSetting", KIND_PKG_ARG0,
            "isPackageAvailable", KIND_PKG_ARG0,
            "checkPackageStartable", KIND_PKG_ARG0,
            "getApplicationHiddenSettingAsUser", KIND_PKG_ARG0,
            "isPackageSuspendedForUser", KIND_PKG_ARG0,
            "isPackageStoppedForUser", KIND_PKG_ARG0,
            "isPackageQuarantinedForUser", KIND_PKG_ARG0,
            "isPackageDebuggable", KIND_PKG_ARG0,
            "getTargetSdkVersion", KIND_PKG_ARG0,
            "getSplashScreenTheme", KIND_PKG_ARG0,
            "getUidForSharedUser", KIND_PKG_ARG0,
            "hasSigningCertificate", KIND_PKG_ARG0,
            "getArchivedPackage", KIND_PKG_ARG0,
            "getArchivedAppIcon", KIND_PKG_ARG0,
            "isAppArchivable", KIND_PKG_ARG0,
            "getLaunchIntentSenderForPackage", KIND_PKG_ARG0,
            "requestPackageChecksums", KIND_PKG_ARG0,
            "getDeclaredSharedLibraries", KIND_PKG_ARG0,
            "checkPermission", KIND_PKG_ARG1,
            "getPropertyAsUser", KIND_PKG_ARG1,
            "checkSignatures", KIND_PKG_PAIR,
            "canPackageQuery", KIND_PKG_PAIR,
            "checkUidSignatures", KIND_UID_PAIR,
            "getPackageInfoVersioned", KIND_VERPKG_STR8,
            "getActivityInfo", KIND_COMPNAME_STR16,
            "getServiceInfo", KIND_COMPNAME_STR16,
            "getReceiverInfo", KIND_COMPNAME_STR16,
            "getProviderInfo", KIND_COMPNAME_STR16,
            "getComponentEnabledSetting", KIND_COMPNAME_STR16,
            "resolveContentProvider", KIND_AUTHORITY,
            "getPermissionInfo", KIND_AUTHORITY,
            "queryPermissionsByGroup", KIND_AUTHORITY,
            "canonicalToCurrentPackageNames", KIND_STR16_ARRAY,
            "currentToCanonicalPackageNames", KIND_STR16_ARRAY,
            "resolveIntent", KIND_RESOLVE_SINGLE,
            "resolveService", KIND_RESOLVE_SINGLE,
            "queryIntentActivities", KIND_INTENT,
            "queryIntentReceivers", KIND_INTENT,
            "queryIntentServices", KIND_INTENT,
            "queryIntentContentProviders", KIND_INTENT,
            "getPackagesForUid", KIND_UID_ARG0,
            "getNameForUid", KIND_UID_ARG0,
            "hasUidSigningCertificate", KIND_UID_ARG0,
            "getNamesForUids", KIND_UID_ARRAY,
            "checkUidPermission", KIND_PERM_UID,
            "getInstalledPackages", KIND_BULK_APPS,
            "getInstalledApplications", KIND_BULK_APPS,
            "getPackagesHoldingPermissions", KIND_PERM_PKGS_BULK,
            "getPersistentApplications", KIND_BULK_FLAGS,
            "getAllPackages", KIND_STR16_LIST,
            "getAppOpPermissionPackages", KIND_STR16_LIST,
            "getSharedLibraries", KIND_BULK_REPLY,
            "queryContentProviders", KIND_BULK_REPLY,
            "queryInstrumentation", KIND_BULK_REPLY,
            "queryInstrumentationAsUser", KIND_BULK_REPLY,
            "queryProperty", KIND_BULK_REPLY,
            "getChangedPackages", KIND_CHANGED_PKGS },
        { "android.content.pm.IPackageManagerNative$Stub", IFACE_PMN,
            "getPackageUid", KIND_PKG_ARG0,
            "getInstallerForPackage", KIND_PKG_ARG0,
            "getVersionCodeForPackage", KIND_PKG_ARG0,
            "getTargetSdkVersionForPackage", KIND_PKG_ARG0,
            "isAudioPlaybackCaptureAllowed", KIND_STR16_ARRAY,
            "getLocationFlags", KIND_PKG_ARG0,
            "getNamesForUids", KIND_UID_ARRAY },
        { "android.permission.IPermissionManager$Stub", IFACE_PERM,
            "checkPermission", KIND_PKG_ARG0,
            "checkUidPermission", KIND_UID_ARG0,
            "getPermissionFlags", KIND_PKG_ARG0,
            "getAllPermissionStates", KIND_PKG_ARG0,
            "getPermissionInfo", KIND_AUTHORITY,
            "queryPermissionsByGroup", KIND_AUTHORITY },
        { "android.content.pm.ILauncherApps$Stub", IFACE_LAUNCHER,
            "getApplicationInfo", KIND_PKG_ARG1,
            "isPackageEnabled", KIND_PKG_ARG1,
            "getLauncherActivities", KIND_LAUNCHER_ACTS,
            "getShortcutConfigActivities", KIND_LAUNCHER_ACTS,
            "getPreInstalledSystemPackages", KIND_STR16_LIST },
        { "android.app.IActivityManager$Stub", IFACE_AM,
            "checkPermission", KIND_PERM_PID_UID,
            "getContentProviderExternal", KIND_AUTHORITY,
            "getHistoricalProcessExitReasons", KIND_PKG_ARG0,
            "getPackageProcessState", KIND_PKG_ARG0,
            "getUidProcessState", KIND_UID_ARG0,
            "getUidLastIdleElapsedTime", KIND_UID_ARG0,
            "getRunningAppProcesses", KIND_BULK_REPLY,
            "getRunningExternalApplications", KIND_BULK_REPLY,
            "broadcastIntentWithFeature", KIND_AM_BROADCAST,
            "broadcastIntent", KIND_AM_BROADCAST,
            "getIntentSenderWithFeature", KIND_AM_BROADCAST,
            "getIntentSender", KIND_AM_BROADCAST,
            "getContentProvider", KIND_AM_BROADCAST },
        { "com.android.internal.view.IInputMethodManager$Stub", IFACE_IMM,
            "getInputMethodList", KIND_BULK_REPLY,
            "getEnabledInputMethodList", KIND_BULK_REPLY,
            "getInputMethodListLegacy", KIND_BULK_REPLY,
            "getEnabledInputMethodListLegacy", KIND_BULK_REPLY },
        { "android.view.accessibility.IAccessibilityManager$Stub", IFACE_A11Y,
            "getInstalledAccessibilityServiceList", KIND_BULK_REPLY,
            "getEnabledAccessibilityServiceList", KIND_BULK_REPLY },
        { "android.app.usage.IUsageStatsManager$Stub", IFACE_USAGE,
            "isAppInactive", KIND_PKG_ARG0,
            "getAppStandbyBucket", KIND_PKG_ARG0 },
        { "android.content.pm.IPackageInstaller$Stub", IFACE_INST,
            "createSession", KIND_INST_SESSION,
            "getAllSessions", KIND_BULK_REPLY,
            "getStagedSessions", KIND_BULK_REPLY,
            "getMySessions", KIND_PKG_ARG0,
            "getSessionInfo", KIND_BULK_REPLY,
            "uninstall", KIND_VERPKG_STR8,
            "uninstallExistingPackage", KIND_VERPKG_STR8,
            "installExistingPackage", KIND_PKG_ARG0,
            "requestArchive", KIND_PKG_ARG0,
            "requestUnarchive", KIND_PKG_ARG0,
            "checkInstallConstraints", KIND_PKG_PAIR,
            "waitForInstallConstraints", KIND_PKG_PAIR },
        { "android.content.pm.IShortcutService$Stub", IFACE_SHORTCUT,
            "getShortcuts", KIND_BULK_REPLY,
            "getShareTargets", KIND_BULK_REPLY },
        { "com.android.internal.app.IAppOpsService$Stub", IFACE_APPOPS,
            "checkPackage", KIND_APPOPS_UID_PKG,
            "checkOperation", KIND_APPOPS_OP_PKG,
            "noteOperation", KIND_APPOPS_OP_PKG,
            "checkOperationRaw", KIND_APPOPS_OP_PKG,
            "getPackagesForOps", KIND_BULK_REPLY },
    };

    public static void main(String[] args) {
        int sdk = getSdkInt();
        if (sdk > 0) System.out.println("sdk " + sdk);
        System.out.println("intent_ext " + (hasIntentExtendedFlags() ? 1 : 0));
        System.out.println("uri_flat " + (hasFlatUriParcel() ? 1 : 0));
        for (Object[] row : SPEC) {
            emit((String) row[0], (Integer) row[1], row);
        }
    }

    private static int getSdkInt() {
        try {
            Class<?> verCls = Class.forName("android.os.Build$VERSION");
            return verCls.getField("SDK_INT").getInt(null);
        } catch (Throwable ignored) {
            return 0;
        }
    }

    private static boolean hasFlatUriParcel() {
        try {
            Class<?> parcelCls = Class.forName("android.os.Parcel");
            Class<?> uriCls = Class.forName("android.net.Uri");
            Object p = parcelCls.getMethod("obtain").invoke(null);
            try {
                Object uri = uriCls.getMethod("fromParts", String.class, String.class, String.class)
                                   .invoke(null, "p", "s", null);
                uriCls.getMethod("writeToParcel", parcelCls, uriCls).invoke(null, p, uri);
                byte[] bytes = (byte[]) parcelCls.getMethod("marshall").invoke(p);
                /* Android 14+ OpaqueUri writes TYPE_ID(2) + single String8("p:s");
                 * Android 12-13 writes TYPE_ID(2) + String8("p") + Part(ssp) + Part(frag). */
                if (bytes != null && bytes.length >= 12 && bytes[0] == 2) {
                    if (bytes[4] == 3 && bytes[8] == 'p' && bytes[9] == ':' && bytes[10] == 's') {
                        return true;
                    }
                    if (bytes[4] == 1 && bytes[8] == 'p' && bytes[9] == 0) {
                        return false;
                    }
                }
            } finally {
                parcelCls.getMethod("recycle").invoke(p);
            }
        } catch (Throwable ignored) {
        }
        return getSdkInt() >= 34;
    }

    private static boolean hasIntentExtendedFlags() {
        try {
            Class<?> parcelCls = Class.forName("android.os.Parcel");
            Class<?> intentCls = Class.forName("android.content.Intent");
            Object p = parcelCls.getMethod("obtain").invoke(null);
            try {
                final String probePkg = "khush.probe";
                Object intent = intentCls.getConstructor(String.class).newInstance("a");
                intentCls.getMethod("setPackage", String.class).invoke(intent, probePkg);
                intentCls.getMethod("writeToParcel", parcelCls, int.class).invoke(intent, p, 0);
                byte[] bytes = (byte[]) parcelCls.getMethod("marshall").invoke(p);
                /* mAction("a",8B) + mData(0,4B) + mType(-1,4B) + mIdentifier(-1,4B) = 20B;
                 * scan dynamically for String8(probePkg) to measure mFlags [+ mExtendedFlags]. */
                if (bytes != null && bytes.length >= 36) {
                    byte[] needle = probePkg.getBytes("US-ASCII");
                    for (int off = 20; off + 4 + needle.length + 1 <= bytes.length; off += 4) {
                        if (bytes[off] == needle.length && bytes[off + 1] == 0 &&
                            bytes[off + 2] == 0 && bytes[off + 3] == 0 &&
                            bytes[off + 4 + needle.length] == 0) {
                            boolean match = true;
                            for (int k = 0; k < needle.length; k++) {
                                if (bytes[off + 4 + k] != needle[k]) {
                                    match = false;
                                    break;
                                }
                            }
                            if (match) return (off - 20) >= 8;
                        }
                    }
                }
            } finally {
                parcelCls.getMethod("recycle").invoke(p);
            }
        } catch (Throwable ignored) {
        }
        try {
            Class.forName("android.content.Intent").getDeclaredField("mExtendedFlags");
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static void emit(String className, int iface, Object[] row) {
        try {
            Class<?> stub = Class.forName(className);
            for (int i = 2; i + 1 < row.length; i += 2) {
                try {
                    Field f = stub.getDeclaredField("TRANSACTION_" + row[i]);
                    f.setAccessible(true);
                    int tx = f.getInt(null);
                    if (tx > 0) System.out.println("code " + iface + " " + row[i + 1] + " " + tx);
                } catch (NoSuchFieldException ignored) {
                }
            }
        } catch (Throwable ignored) {
        }
    }
}
