# FreeaimlikeVCNE
GTA VC Android (AML) free-aim plugin with over-the-shoulder aim camera.
Build: push to GitHub -> Actions -> download artifact (libFreeaimlikeVCNE.so + FreeaimlikeVCNE.ini).
Old libFreeAimVC.so / com_freeaimvc_aml.ini must be removed (do not run both).

## Debug log
v1.5.2 writes `FreeaimlikeVCNE_debug.txt` into the AML config folder (next to `FreeaimlikeVCNE.ini`; usually `/sdcard/Android/data/<game package>/files/AML/configs/`). While you aim it prints a status line every ~4 s (`hb: ...`). Send this file if aiming still does not work. Set `Debug=0` in the ini to turn it off.
