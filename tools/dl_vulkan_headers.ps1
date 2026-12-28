$ErrorActionPreference = 'Stop'
$url = 'https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.328.zip'
$zip = Join-Path $env:TEMP 'vh.zip'
$dst = Join-Path $env:TEMP 'vh'
Invoke-WebRequest -Uri $url -OutFile $zip
Expand-Archive -Path $zip -DestinationPath $dst -Force
Copy-Item -Recurse -Force (Join-Path $dst 'Vulkan-Headers-1.4.328\include\vulkan\*') 'third_party\vulkan-headers\include\vulkan\'
Remove-Item $zip
Remove-Item -Recurse -Force $dst
(Get-ChildItem 'third_party\vulkan-headers\include\vulkan').Count
