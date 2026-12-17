# Records the SHA-256 of the linked ELF and the SELF packed from it, so
# tools/vita/deploy.py can prove a crash-symbolization ELF belongs to the
# eboot.bin inside a VPK. Run as: cmake -DELF=.. -DSELF=.. -DOUT=.. -P stamp.cmake
file(SHA256 "${ELF}" elf_hash)
file(SHA256 "${SELF}" self_hash)
file(WRITE "${OUT}" "elf_sha256=${elf_hash}\nself_sha256=${self_hash}\n")
