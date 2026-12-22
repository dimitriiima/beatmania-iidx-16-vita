#!/bin/bash
# build_vita_megamix.sh - traduz (se a imagem mudou) e gera o VPK do beatmania IIDX 16 MEGAMIX; copia para Downloads.
# Uso: bash /c/ps2rc_work/vita/build_vita_megamix.sh [jobs]
cd /c/ps2rc_work/PS2RC || exit 1
W=/c/ps2rc_work/work
[ -f "$W/megamix/image.elf" ] || { echo "falta work/megamix/image.elf: rode antes  python3 megamix_prep.py"; exit 1; }
[ -d /c/ps2rc_work/megamix/pylib ] && export PYTHONPATH="/c/ps2rc_work/megamix/pylib${PYTHONPATH:+:$PYTHONPATH}"
if [ ! -f "$W/trans_megamix/stats.json" ] || [ "$W/megamix/image.elf" -nt "$W/trans_megamix/stats.json" ] \
   || [ /c/ps2rc_work/packs/SLPM-55221_MEGAMIX/hooks.def -nt "$W/trans_megamix/stats.json" ] \
   || [ /c/ps2rc_work/packs/SLPM-55221_MEGAMIX/runtime_syms.txt -nt "$W/trans_megamix/stats.json" ] \
   || [ ps2rc/analysis/functions.py -nt "$W/trans_megamix/stats.json" ] || [ ps2rc/backend_c.py -nt "$W/trans_megamix/stats.json" ] \
   || [ ps2rc/pipeline/translate.py -nt "$W/trans_megamix/stats.json" ]; then
  echo "traduzindo o jogo com o MEGAMIX ..."
  python3 ps2rc/pipeline/translate.py --pack SLPM-55221_MEGAMIX || exit 1
fi
G=/c/ps2rc_work/packs/SLPM-55221_MEGAMIX
if [ ! -f "$G/src/mmx_vu1_gen.c" ] || [ "$W/megamix/image.elf" -nt "$G/src/mmx_vu1_gen.c" ] || [ "$G/vu1gen.py" -nt "$G/src/mmx_vu1_gen.c" ]; then
  echo "gerando os programas da VU1 (fundos dos menus) ..."
  PYTHONPATH=".${PYTHONPATH:+:$PYTHONPATH}" python3 "$G/vu1gen.py" "$W/megamix/image.elf" \
    /c/ps2rc_work/packs/SLPM-55221_v1.02/analysis/vu_programs.json "$G/src/mmx_vu1_gen.c" \
    || { rm -f "$G/src/mmx_vu1_gen.c"; echo "(sem os programas nativos da VU1: o interpretador roda, mais lento)"; }
fi
export VPK_OUT=${VPK_OUT:-$(cygpath "$USERPROFILE")/Downloads}
export VITA_SCE_SYS=${VITA_SCE_SYS:-$G/sce_sys}              # icone e LiveArea do MEGAMIX
export VITA_TITLE=${VITA_TITLE:-"beatmania IIDX 16 MEGAMIX"}
export VITA_TITLE_ID=${VITA_TITLE_ID:-PSRC00017}
export VITA_VPK=${VITA_VPK:-ps2rc_bm16_megamix.vpk}
OUT="$VPK_OUT/$VITA_VPK"
[ -f "$OUT" ] && mv -f "$OUT" "${OUT%.vpk}_anterior.vpk"      # o VPK antigo nao se confunde com o novo
if bash mk/build.sh --pack SLPM-55221_MEGAMIX vita "${1:-4}" && [ -s "$OUT" ]; then
  V=$(sed -n 's/.*"\(.*\)".*/\1/p' "$G/src/mmx_version.h")
  echo; echo "=== PRONTO: $VITA_VPK novo em Downloads (versao $V). Instale este no Vita. ==="
else
  echo; echo "=== ERRO: o VPK NAO foi gerado. Copie as ultimas linhas acima e mande para o Claude. ==="
  echo "    (o VPK antigo ficou como ${VITA_VPK%.vpk}_anterior.vpk)"
  exit 1
fi
