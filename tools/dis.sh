source /opt/toolchains/dc/kos/environ.sh >/dev/null 2>&1
sh-elf-objdump -d "$(dirname "$0")/../test/$1.elf" --disassemble=_$2 | cut -f1,3- | tail -n +7
