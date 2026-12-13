with open("Makefile", "r", errors="replace") as f:
mk = f.read()

c_flags = "-Os -ffunction-sections -fdata-sections"
ld_flags = "-Wl,--gc-sections"

if "-Os" not in mk:
mk = f"EE_CFLAGS += {c_flags}\n" + mk

if "--gc-sections" not in mk:
mk = mk + f"\nEE_LDFLAGS += {ld_flags}\n"

if "mips64r5900el-ps2-elf-strip" not in mk:
mk = mk + "\nstrip:\n\tmips64r5900el-ps2-elf-strip -s $(EE_BIN)\n"

with open("Makefile", "w", newline="\n") as f:
f.write(mk)

print("OK: Makefile atualizado.")
