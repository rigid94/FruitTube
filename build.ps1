# build.ps1 [arguments] - run make for this app in Docker (clang + the PS5 payload SDK v0.50).
#   .\build.ps1 ffmpeg          once: the FFmpeg libraries for the console (build\ffmpeg\ps5)
#   .\build.ps1                 build\fruittube.elf
#   .\build.ps1 release         build\install-fruittube.elf
#   .\build.ps1 test            the PC test of the JSON and playlist reading
#   .\build.ps1 send PS5=<ip>   send build\fruittube.elf to the console's ELF loader
# Docker Desktop must be running. The app builds against FruitBasket's SDK: clone FruitBasket v0.2.9 next to this
# folder (..\FruitBasket), or set $env:FRUITBASKET to where it is.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$fb = if ($env:FRUITBASKET) { $env:FRUITBASKET } else { Join-Path $here '..\FruitBasket' }
if (-not (Test-Path (Join-Path $fb 'sdk\app.mk'))) {
    throw "FruitBasket not found at $fb. Run: git clone --branch v0.2.9 https://github.com/hadobedo/FruitBasket `"$fb`""
}
$fb = (Resolve-Path $fb).Path
$image = 'fruitbasket-build:0.50'
docker image inspect $image *> $null
if ($LASTEXITCODE -ne 0) {
    docker build -t $image $here
    if ($LASTEXITCODE -ne 0) { throw 'building the build image failed' }
}
if ($args.Count -gt 0 -and $args[0] -eq 'ffmpeg') {
    docker run --rm -v "${here}:/src/FruitTube" -w /src/FruitTube $image sh tools/ffmpeg-libs.sh ps5
} else {
    docker run --rm -v "${here}:/src/FruitTube" -v "${fb}:/src/FruitBasket" -w /src/FruitTube $image make @args
}
if ($LASTEXITCODE -ne 0) { throw 'the build failed' }
