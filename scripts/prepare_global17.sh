# Sourced only by the batch layout stage of rebuild_global17.py.
[[ -f "$TURNER_ROOT/out/.global17-layout" ]] || {
  echo "Use scripts/rebuild_global17.py with a fresh work directory" >&2
  exit 1
}
prepare_global17=1
mkdir -p "$OUT" "$BDIR"
TOP_DIR="$BDIR/_top"
if [[ $BDIR == */batch12_build ]]; then
  mkdir -p "$TOP_DIR/vendor/mediatek/kernel_modules"
  ln -s "$CM" "$TOP_DIR/vendor/mediatek/kernel_modules/connectivity"
fi
# MiCode goya builds VCU interfaces alongside VCP for these two modules.
global17_vdec_objects="vdec/vdec_common_if.o vdec/vdec_vcu_if.o"
global17_venc_objects="venc/venc_common_if.o venc/venc_vcu_if.o"
# The caller derives one symbol table from all supplied modules after layout.
merge_all_symvers() { :; }
record_global17() {
  local group="$1" path="$2"
  shift 2
  if [[ $group == wlan_drv_gen4m_6991_6653_triband ]]; then
    set -- "$@" CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH=y CONFIG_MTK_WIFI_CONNV3_SUPPORT=y TOP="$TOP_DIR"
  fi
  printf '%s\0' "M=$path" "$@" > "$BDIR/$group/.global17-args"
}
