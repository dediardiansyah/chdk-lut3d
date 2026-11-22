# CHDK 3D LUT

**Pakai LUT langsung di kamera — Canon IXUS 105 / PowerShot SD1300 IS**

**Bahasa Indonesia** · [English](README.en.md)

CHDK dengan modul tambahan `lut3d.flt`. Pilih LUT dari file `.cube`, lalu
setiap foto langsung keluar dengan warna LUT itu. Tidak perlu diedit lagi.

![Semua LUT bawaan pada satu foto](docs/looks.jpg)

| | |
|---|---|
| Kamera | Canon IXUS 105 / PowerShot SD1300 IS / IXY 200F |
| Firmware | **1.00d** saja |
| Berbasis | CHDK 1.6.1 |
| Waktu per foto | sekitar 6 detik |

## 1. Instalasi

**Yang dibutuhkan:**

- PC Windows 10/11 dan card reader
- Kartu SD
- Satu foto JPG asli (belum diedit) dari kamera ini
- Download [CHIMP 0.9.5-fix.1](https://github.com/dediardiansyah/CHIMP/releases/download/v0.9.5-fix.1/CHIMP-0.9.5-fix.1.zip)
- Download zip CHDK LUT dari [Releases](../../releases)

1. **Siapkan kartu dengan CHIMP.** Isi kartu akan **terhapus**, jadi backup
   foto dulu.
   1. Ekstrak `CHIMP-0.9.5-fix.1.zip`, jalankan `CHIMP.exe`, lalu klik **Yes**
      saat diminta izin admin.
   2. **Detect Card:** pilih kartu SD.
   3. **Detect Camera:** pilih foto JPG dari kamera ini. **Firmware Version**
      harus **1.00D**; kalau bukan, berhenti di sini karena zip ini hanya
      untuk 1.00d. Kalau muncul *Canon Firmware Revision Not Found*, pakai
      foto lain yang belum diedit.
   4. **Action:** pilih **Install CHDK Stable**, lalu setujui peringatan
      format. Kalau Windows menawarkan untuk memformat disk, klik **Cancel**;
      CHIMP yang memformat.
   5. Tunggu sampai **Installation completed**, lalu tutup CHIMP.
2. **Salin CHDK LUT ke kartu.** CHIMP tadi memasang CHDK biasa (tanpa LUT),
   jadi sekarang diganti dengan versi LUT.
   1. Kalau kartu tidak muncul di Explorer, cabut lalu colok lagi card
      reader-nya.
   2. Ekstrak zip CHDK LUT dari Releases.
   3. Kartu di atas 4 GB muncul sebagai dua drive di Explorer. Salin ke
      masing-masing, pilih **Replace** kalau ditanya:
      - Drive **`CANON_LARGE`** (yang besar): seluruh isi zip.
      - Drive yang **kecil**: `DISKBOOT.BIN` saja.

      Kartu 4 GB ke bawah hanya punya satu drive: salin seluruh isi zip ke
      situ.
   4. Hapus `PS.FI2` dari kedua drive. File itu dari CHDK biasa dan tidak
      cocok dengan CHDK LUT.
3. **Kunci kartu** (geser lock switch), lalu nyalakan kamera. Logo CHDK muncul
   sebentar.

Untuk update CHDK LUT, cukup ulangi langkah 2. Jangan pakai fitur update
CHIMP untuk kartu ini, karena CHIMP memasang CHDK biasa tanpa modul LUT.

## 2. Pemakaian

CHDK memakai tombol **Playback** (▶) sebagai tombol ALT: ditekan sebentar
untuk masuk atau keluar dari **ALT mode** (menu CHDK), ditahan agak lama
untuk melihat foto seperti biasa.

1. Tekan **Playback** sebentar. Tulisan `<ALT>` muncul di bawah layar.
2. Tekan **MENU**, lalu buka **Enhanced Photo Operations → 3D LUT (JPEG)**.
3. **LUT file** → pilih file dari `CHDK/LUTS/`, misalnya `WES.L3D`.
4. **Enable 3D LUT → On**.
5. Tekan **MENU** untuk menutup menu, lalu tekan **Playback** sebentar lagi
   sampai tulisan `<ALT>` hilang. Sekarang foto seperti biasa.

Nama LUT tampil di kiri bawah layar. Bisa disembunyikan di **OSD parameters →
Show 3D LUT name**, atau dipindah lewat OSD layout editor.

**Setting yang disarankan:**

| Setting | Nilai |
|---|---|
| My Colors | **Off** |
| White balance | Auto, atau preset sesuai cahaya |
| EV | +0.3 sampai +0.7; **−1** kalau membelakangi langit terang |

**LUT bawaan:** `WES`, `GLOOMY`, `CLASNEG` (Classic Negative), `MONO` (hitam
putih).

## 3. Menambah LUT sendiri

**Mendapatkan file `.cube`:**

- Download LUT gratis, misalnya dari [FreshLUTs](https://freshluts.com).
- Atau buat sendiri dari foto yang sudah diedit:
  - **Photoshop:** edit dengan adjustment layer, lalu **File → Export →
    Color Lookup Tables**, pilih **CUBE**.
  - **DaVinci Resolve** (gratis): di halaman **Color**, klik kanan klip →
    **Generate LUT → 33 Point Cube**.

Pilih LUT 3D untuk foto biasa (sRGB), bukan untuk video log (S-Log, V-Log,
C-Log). Banyak LUT gratis tidak boleh dibagikan ulang, jadi cek lisensinya.

**Mengubah jadi `.L3D`:** butuh Python 3, bisa di PC atau HP (misalnya
Pydroid).

1. Download `cube2l3d.zip` dari [Releases](../../releases), lalu ekstrak.
   Isinya `cube2l3d.py` dan `base.json`.
2. Taruh file `.cube` di folder yang sama, lalu jalankan (di Windows pakai
   `python` kalau `python3` tidak dikenal):

   ```sh
   python3 cube2l3d.py MyLut.cube MYLUT.L3D --profile base.json
   ```

   Prosesnya sekitar satu menit.
3. Salin `MYLUT.L3D` ke `CHDK/LUTS/`, lalu pilih di menu.

- Nama file maksimal 8 karakter sebelum `.L3D`.
- Tambahkan `--ev 0.5` kalau hasilnya ingin lebih terang.

## 4. Pesan error

| Pesan | Solusi |
|---|---|
| `LUT: no file selected` | pilih file di **LUT file** |
| `LUT: cannot open file` | file tidak ada di kartu; salin lagi |
| `LUT: old .L3D, convert again` | konversi ulang `.cube`-nya |
| `LUT: bad .L3D file`, `LUT: file truncated` | file rusak; salin lagi |
| `LUT: out of memory` | matikan modul atau script lain |
| `LUT: WB out of range`, `LUT: camera WB unknown` | coba setting white balance lain |
| `LUT: busy, shot without look` | foto lagi |
| `incorrect module version` | `DISKBOOT.BIN` dan folder `CHDK` harus dari zip yang sama |

## 5. Batasan

- Live view tidak menampilkan LUT; hanya foto hasilnya.
- File RAW/DNG tidak diubah.
- Di bawah lampu rumah yang kuning, warnanya belum seakurat cahaya siang.
- Di ISO tinggi, noise warna bisa sedikit lebih terlihat.

## 6. Kredit dan lisensi

- [CHDK](https://chdk.fandom.com/) dan para developernya.

Software ini diberikan apa adanya, tanpa garansi; risiko ditanggung sendiri.
Tidak berafiliasi dengan Canon. Lisensi GPL, sama seperti CHDK (lihat
`COPYING`).

Cara kerja, build, dan porting ke kamera lain:
[docs/DEVELOPER.md](docs/DEVELOPER.md) (bahasa Inggris).
