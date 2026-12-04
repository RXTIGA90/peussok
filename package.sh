# builds dist/Peussok-<version> and a zip
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"; V=$(grep -oE 'APP_VERSION L"[^"]+' src/base.h | cut -d'"' -f2); N=Peussok-$V
bash build.sh || exit 1
rm -rf "dist/$N" "dist/$N.zip"; mkdir -p "dist/$N"
cp build/Peussok.exe "dist/$N/"; cp LICENSE README.txt 설명서.txt "dist/$N/"
cp -r engine "dist/$N/engine"; rm -f "dist/$N"/engine/engines/*/*.log "dist/$N"/engine/manifest.json.bak
(cd dist && python -c "import shutil,sys;shutil.make_archive(sys.argv[1],'zip','.',sys.argv[1])" "$N")
ls -la dist; sha256sum "dist/$N.zip" | cut -c1-16
