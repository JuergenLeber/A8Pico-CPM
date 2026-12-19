; EXPORT.COM - copies files from a CP/M drive to the cartridge folder
; that drive C: shows (/CPM/C or the one selected with CD)
;
; EXPORT B:NAME.EXT   wildcards are allowed, existing files are replaced
;
; The engine writes the file (port 41h, see F_EXPORT in engine/cpm.c). This program only
; reads it through the BDOS. 8080 syntax of ASM.COM, assembled by tools/asm80.py.

BDOS	EQU	5
FCB1	EQU	5CH
DBUF	EQU	80H
PORT	EQU	41H

	ORG	100H
	LXI	SP,STACK
	LDA	FCB1		; drive: 0 = current, 1 = A: ...
	ORA	A
	JNZ	HAVEDR
	MVI	C,25
	CALL	BDOS
	INR	A
HAVEDR:	STA	DRIVE
	LXI	D,MUSAGE
	MOV	B,A
	LDA	FCB1+1
	CPI	' '
	JZ	QUIT
	MOV	A,B
	LXI	D,MSAME
	CPI	3
	JZ	QUIT

; collect all names first, because other BDOS calls disturb the search
	LXI	H,NAMES
	SHLD	PTR
	MVI	C,17
SEARCH:	LXI	D,FCB1
	CALL	BDOS
	CPI	0FFH
	JZ	FOUND
	RRC			; entry number * 32
	RRC
	RRC
	ADI	DBUF+1
	MOV	L,A
	MVI	H,0
	XCHG
	LHLD	PTR
	XCHG			; HL = directory entry, DE = list
	MVI	B,11
COLL:	MOV	A,M
	ANI	7FH		; without attributes
	STAX	D
	INX	H
	INX	D
	DCR	B
	JNZ	COLL
	XCHG
	SHLD	PTR
	LDA	COUNT
	INR	A
	STA	COUNT
	MVI	C,18
	JMP	SEARCH

FOUND:	LXI	D,MNONE
	LDA	COUNT
	ORA	A
	JZ	QUIT
	LXI	H,NAMES
	SHLD	PTR

; one file
NEXT:	LXI	D,FCB
	LDA	DRIVE
	STAX	D
	INX	D
	LHLD	PTR
	MVI	B,11
NAME:	MOV	A,M
	STAX	D
	INX	H
	INX	D
	DCR	B
	JNZ	NAME
	SHLD	PTR
	CALL	SHOW
	CALL	OPEN
	JZ	RDERR
	LXI	D,BUF
	MVI	C,26
	CALL	BDOS
	LXI	D,FCB		; file size in records
	MVI	C,35
	CALL	BDOS
	XRA	A
	STA	TRIM
	LHLD	FCB+33
	SHLD	RECS
	MOV	A,H
	ORA	L
	JZ	BEGIN

; The end of a text file is filled up with 1Ah: leave these bytes out. Drive C: adds
; them again, so programs do not change either.
	DCX	H
	SHLD	FCB+33
	LXI	D,FCB
	MVI	C,33
	CALL	BDOS
	ORA	A
	JNZ	RDERR
	LXI	H,BUF+127
	MVI	B,0
TAIL:	MOV	A,M
	CPI	1AH
	JNZ	TAILED
	DCX	H
	INR	B
	MOV	A,B
	CPI	128
	JNZ	TAIL
TAILED:	MOV	A,B
	STA	TRIM
	CALL	OPEN		; back to the start
	JZ	RDERR

BEGIN:	LDA	TRIM
	MOV	B,A
	LHLD	RECS
	LXI	D,FCB
	MVI	C,1
	OUT	PORT
	ORA	A
	JNZ	WRERR
COPY:	LHLD	RECS
	MOV	A,H
	ORA	L
	JZ	DONE
	DCX	H
	SHLD	RECS
	LXI	D,FCB
	MVI	C,20
	CALL	BDOS
	ORA	A
	JNZ	RDERR
	LXI	D,BUF
	MVI	C,2
	OUT	PORT
	ORA	A
	JNZ	WRERR
	JMP	COPY
DONE:	MVI	C,3
	OUT	PORT
	ORA	A
	JNZ	WRERR
	LXI	D,MOK
	MVI	C,9
	CALL	BDOS
	LXI	H,COUNT
	DCR	M
	JNZ	NEXT
	JMP	0		; warm start: drive C: is read again

RDERR:	LXI	D,MREAD
	JMP	QUIT
WRERR:	LXI	D,MWRITE
QUIT:	MVI	C,9
	CALL	BDOS
	JMP	0		; also cancels an unfinished file

; opens FCB from its first record, Z = not found
OPEN:	LXI	H,FCB+12
	MVI	B,24
	XRA	A
CLEAR:	MOV	M,A
	INX	H
	DCR	B
	JNZ	CLEAR
	LXI	D,FCB
	MVI	C,15
	CALL	BDOS
	INR	A
	RET

; prints the name in FCB
SHOW:	LXI	H,FCB+1
	MVI	B,11
SHOW1:	MOV	A,B
	CPI	3
	MVI	E,'.'
	CZ	PUTC
	MOV	E,M
	MOV	A,E
	CPI	' '
	CNZ	PUTC
	INX	H
	DCR	B
	JNZ	SHOW1
	RET
PUTC:	PUSH	H
	PUSH	B
	MVI	C,2
	CALL	BDOS
	POP	B
	POP	H
	RET

MUSAGE:	DB	'Copies files to the folder of drive C: (see CD).',13,10
	DB	'Usage: EXPORT B:NAME.EXT   or   EXPORT B:*.TXT$'
MSAME:	DB	'The files of drive C: are already there.$'
MNONE:	DB	'No file$'
MREAD:	DB	'  cannot be read$'
MWRITE:	DB	'  could not be written$'
MOK:	DB	'  OK',13,10,'$'

COUNT:	DB	0
DRIVE:	DS	1
TRIM:	DS	1
RECS:	DS	2
PTR:	DS	2
FCB:	DS	36
BUF:	DS	128
	DS	64
STACK:	DS	0
NAMES:	DS	0		; 11 bytes per file

	END
