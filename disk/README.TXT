A8PICO-CPM

A: read-only disk in the cartridge
B: 256K on the cartridge, for your files
   Saved when the A> or B> prompt appears.
C: the files in the folder /CPM/C of the cartridge,
   read-only. To bring files in: PIP B:=C:NAME.EXT

SPEED    measures the Z80 speed
STAT     disk space
PIP B:=A:README.TXT   copies a file
CD       shows the folder of C: and its subfolders
CD NAME  into a subfolder, CD .. one up, CD / back
EXPORT B:NAME.EXT     copies a file to that folder,
                      replaces an existing one
DUMP ASM.COM   long output: Ctrl-S stops it,
         then Ctrl-Q continues, Ctrl-C cancels

Keys: Ctrl + cursor = Ctrl-E X S D
      Option + 1..9, 0 = F1..F10 (Esc P..Y)
      Option + , . - /  = { } ~ `

Terminal: install programs for Heath/Zenith H19,
          VT52 or ADM-3A
