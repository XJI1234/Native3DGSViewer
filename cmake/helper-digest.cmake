file(SHA256 "${HELPER}" digest)
string(REGEX REPLACE "(..)" "0x\\1," digest "${digest}")
file(WRITE "${HEADER}.tmp" "constexpr unsigned char helper_digest[] = {${digest}};\n")
file(COPY_FILE "${HEADER}.tmp" "${HEADER}" ONLY_IF_DIFFERENT)
