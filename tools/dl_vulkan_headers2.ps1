$ErrorActionPreference = 'Stop'
$dst = Join-Path $env:TEMP 'vh2'
Invoke-WebRequest -Uri 'https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.328.zip' -OutFile (Join-Path $env:TEMP 'vh2.zip')
Expand-Archive -Path (Join-Path $env:TEMP 'vh2.zip') -DestinationPath $dst -Force
Copy-Item -Recurse -Force (Join-Path $dst 'Vulkan-Headers-1.4.328\include\vk_video') 'third_party\vulkan-headers\include\'
Remove-Item (Join-Path $env:TEMP 'vh2.zip')
Remove-Item -Recurse -Force $dst
'teleport done'
