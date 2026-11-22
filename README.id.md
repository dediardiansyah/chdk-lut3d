# CHDK 3D LUT

[English](README.md) · **Bahasa Indonesia**

Modul custom CHDK untuk Canon IXUS 105 / PowerShot SD1300 IS. Tinggal pilih
LUT, setiap foto langsung tersimpan dengan warna LUT itu, tidak perlu diedit
lagi.

LUT bawaan: `WES`, `GLOOMY`, `CLASNEG` (Classic Negative), dan `MONO` (hitam
putih). Bisa juga bikin LUT sendiri dari file `.cube`.

![Semua LUT bawaan pada satu foto](docs/looks.jpg)

**Kamera yang didukung:** Canon IXUS 105 / PowerShot SD1300 IS / IXY 200F,
firmware **1.00D** saja. Kamera lain belum didukung.

## 1. Pasang CHDK dengan CHIMP

Yang perlu disiapkan:

- PC/laptop Windows 10/11 dan card reader
- Kartu SD (isinya bakal terhapus, backup dulu)
- 1 foto JPG asli dari kamera, yang belum diedit
- [CHIMP 0.9.5-fix.1](https://github.com/dediardiansyah/CHIMP/releases/download/v0.9.5-fix.1/CHIMP-0.9.5-fix.1.zip)

1. Ekstrak zip CHIMP, buka `CHIMP.exe`, klik **Yes** kalau diminta izin
   admin.
2. **Detect Card:** pilih kartu SD.
3. **Detect Camera:** pilih foto JPG tadi. **Firmware Version** harus
   **1.00D**. Kalau muncul *Canon Firmware Revision Not Found*, pakai foto
   lain yang belum diedit.
4. **Action:** pilih **Install CHDK Stable**, lalu OK di peringatan format.
5. Kalau Windows nawarin format disk, klik **Cancel**. Biar CHIMP yang
   format.
6. Tunggu sampai muncul **Installation completed**.

Kartu di atas 4 GB dibagi CHIMP jadi 2 partisi, di PC muncul sebagai 2 drive:
drive kecil dan `CANON_LARGE`.

## 2. Pasang CHDK LUT

CHIMP memasang CHDK biasa, tanpa LUT. Sekarang ganti dengan versi LUT.

1. Download file `-full.zip` dari [rilis terbaru](../../releases/latest), lalu
   ekstrak.
2. Colok kartu ke PC. Kartu harus tidak terkunci (tombol lock di atas).
3. Copy ke kartu:
   - **Kartu di atas 4 GB** (muncul 2 drive):
     - drive `CANON_LARGE` (yang besar): seluruh isi zip
     - drive yang kecil: `DISKBOOT.BIN` saja
   - **Kartu 4 GB ke bawah** (cuma 1 drive): seluruh isi zip ke drive itu

   Kalau Windows menampilkan *Replace or Skip Files*, pilih **Replace the
   files in the destination**.
4. Hapus file `PS.FI2` (kalau ada 2 drive, hapus di keduanya).
5. Lock kartu: geser tombol kecil di sisi kiri kartu ke bawah, ke arah
   tulisan **LOCK**. CHDK cuma jalan kalau kartunya di-lock, kamera tetap
   bisa menyimpan foto seperti biasa.
6. Masukkan kartu ke kamera, lalu nyalakan. Logo CHDK akan muncul sebentar.

Untuk update, ulangi bagian ini dengan zip yang baru. Jangan pakai fitur
update CHIMP untuk kartu ini, karena CHIMP memasang CHDK biasa tanpa modul
LUT.

## 3. Cara pakai

CHDK memakai tombol **Playback** sebagai tombol ALT: ditekan sebentar untuk
masuk atau keluar dari ALT mode (menu CHDK), ditahan agak lama untuk melihat
foto seperti biasa.

1. Tekan **Playback** sebentar sampai muncul `<ALT>` di layar.
2. Tekan **MENU**, buka **Enhanced Photo Operations > 3D LUT (JPEG)**.
3. Di **LUT file**, pilih LUT-nya, misalnya `WES.L3D`.
4. Ubah **Enable 3D LUT** jadi **On**.
5. Tekan **MENU** untuk keluar, lalu **Playback** sebentar sampai `<ALT>`
   hilang. Tinggal motret.

Biar hasilnya bagus: **My Colors** dimatikan, EV +0.3 sampai +0.7 (−1 kalau
membelakangi langit terang).

Nama LUT tampil di kiri bawah layar. Bisa disembunyikan di **OSD parameters >
Show 3D LUT name**.

## 4. Bikin LUT sendiri

1. Siapkan file `.cube`. Bisa download LUT gratis (misalnya di
   [FreshLUTs](https://freshluts.com)), atau export dari Photoshop
   (**File > Export > Color Lookup Tables**, format **CUBE**) atau DaVinci
   Resolve (di halaman **Color**, klik kanan klip > **Generate LUT > 33 Point
   Cube**). Pilih LUT untuk foto biasa, bukan untuk video log.
2. Download `cube2l3d.zip` dari [rilis terbaru](../../releases/latest),
   ekstrak, lalu taruh file `.cube` di folder yang sama.
3. Jalankan pakai Python 3, bisa di PC atau di HP pakai Pydroid:

   ```sh
   python3 cube2l3d.py NAMAFILE.cube NAMALUT.L3D --profile base.json
   ```

   Ganti `NAMAFILE` dengan nama file `.cube` kamu, dan `NAMALUT` dengan nama
   yang mau muncul di kamera (maksimal 8 karakter). Di Windows, ganti
   `python3` jadi `python` kalau tidak jalan. Prosesnya sekitar 1 menit.
4. Copy file `.L3D` hasilnya ke folder `CHDK/LUTS` di drive `CANON_LARGE`,
   lalu pilih di **LUT file**.

Kalau mau hasilnya lebih terang, tambahkan `--ev 0.5` di akhir perintah.
Banyak LUT gratis tidak boleh dibagikan ulang, jadi cek lisensinya.

## 5. Pesan error

| Pesan | Solusi |
|---|---|
| `LUT: no file selected` | pilih file di **LUT file** |
| `LUT: cannot open file` | file tidak ada di kartu; copy lagi |
| `LUT: old .L3D, convert again` | konversi ulang `.cube`-nya |
| `LUT: bad .L3D file`, `LUT: file truncated` | file rusak; copy lagi |
| `LUT: out of memory` | matikan modul atau script lain |
| `LUT: WB out of range`, `LUT: camera WB unknown` | coba setting white balance lain |
| `LUT: busy, shot without look` | foto lagi |
| `incorrect module version` | `DISKBOOT.BIN` dan folder `CHDK` harus dari zip yang sama |

## 6. Perlu diketahui

- Tiap foto diproses sekitar 6 detik.
- LUT belum kelihatan di layar, baru di hasil foto.
- File RAW/DNG tidak ikut berubah.
- Di bawah lampu rumah yang kuning, warnanya belum seakurat cahaya siang.
- Di ISO tinggi, noise warna bisa sedikit lebih terlihat.

## 7. Kredit dan lisensi

Dibangun di atas [CHDK](https://chdk.fandom.com/) oleh para developer CHDK.
Lisensi GPL, sama seperti CHDK (lihat `COPYING`). Diberikan apa adanya, tanpa
garansi; risiko ditanggung sendiri. Tidak berafiliasi dengan Canon.

Cara kerja, build, dan porting ke kamera lain:
[docs/DEVELOPER.md](docs/DEVELOPER.md) (bahasa Inggris).
