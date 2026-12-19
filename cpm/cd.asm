; CD.COM - selects the cartridge folder that drive C: shows
;
; CD          shows the current folder and its subfolders
; CD NAME     into a subfolder     CD ..   one up     CD /   back to /CPM/C
;
; The engine does all the work (port 41h, see change_dir in engine/cpm.c).

	ORG	100H
	LXI	D,80H		; command line: length, text
	MVI	C,4
	OUT	41H
	JMP	0		; warm start: drive C: is read again

	END
