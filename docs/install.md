# Windows 11 ARM64 Installation Guide

**Supported devices (MediaTek Helio G99 / `MT6789`):**
- **Infinix Note 30** (`x6833b`)
- **Tecno Pova 5** (`lh7n`)

> [!WARNING]
> **Read before starting:**
> - Your bootloader **must be unlocked**.
> - Repartitioning `userdata` **wipes all data on Android**. Back up your files first!
> - **Experimental test build:** Touch, Wi-Fi, Storage, and Display work. **GPU acceleration is not included yet.**

---

## What You Need

1. A Windows 10 or Windows 11 PC.
2. A USB cable.
3. **`Mu-mt6789.img`** (UEFI boot image).
4. A **Windows 11 ARM64** `.iso` file.
5. **`X6833B_WOA_Installer.zip`** (unzip it to a folder on your PC, e.g. `C:\WOA_Installer`).
6. **`platform-tools`** (`fastboot`) on your PC.

---

## Step 1 — Flash UEFI & Enter Mass Storage Mode

1. Boot your phone into **Fastboot mode** and connect it to your PC.
2. Flash the UEFI image and reboot:
   ```powershell
   fastboot flash boot Mu-mt6789.img
   fastboot reboot
   ```
3. When the blue menu (**MtkBootMenu**) appears on your phone, select **USB Mass Storage**.
4. Keep the phone plugged into your PC — Windows will detect the phone's storage as a USB drive. *(If Windows asks to format a disk, click **Cancel**!)*

---

## Step 2 — Partition & Install Windows 11

1. Open the extracted **`X6833B_WOA_Installer`** folder on your PC.
2. Double-click **`START_INSTALLER.bat`** and allow Administrator permission.
3. Follow the prompts on screen:
   - **Choose Windows size:** Type how many GB you want for Windows (for example `64`) and press **Enter**. The script will show how much space stays for Android and ask you to confirm (`Y`).
   - **Select your Windows ISO:** Paste or drag-and-drop the path to your **Windows 11 ARM64 `.iso`** file and press **Enter**.
   - If the ISO has multiple editions (Home / Pro), pick the number you want (or press **Enter** for default).
4. Wait until the installer finishes copying Windows, applying boot/storage fixes, and installing Touch + Wi-Fi drivers.

---

## Step 3 — Boot Windows 11

1. Unplug the USB cable and restart your phone.
2. In **MtkBootMenu**, select **Boot**.
3. Wait a few minutes for Windows to finish initial setup (the phone may reboot once automatically).
4. Complete the Windows welcome screen — you can connect to Wi-Fi or choose **"I don't have internet"** to create a local account.

---

## How to Go Back to Android

1. Boot to **Fastboot** and flash your stock `boot.img` back:
   ```powershell
   fastboot flash boot boot.img
   fastboot reboot recovery
   ```
2. On the **first** boot back to Android, go to **Recovery** and do **Wipe Data / Format Data** once (because Android's partition size changed). After that, Android will boot normally with your remaining space.
