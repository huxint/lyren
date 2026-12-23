# NixOS 与 Home Manager 安装

Lyren 的 flake 提供 `x86_64-linux` 和 `aarch64-linux` 软件包，并通过 Cachix (`lyren.cachix.org`) 提供预编译二进制缓存。以下示例适用于已启用 flakes 的现有 NixOS 或 Home Manager 配置。

## 快速试跑

通过 `--accept-flake-config` 使用二进制缓存免编译启动:

```sh
nix run --accept-flake-config github:huxint/lyren
```

## 二进制缓存 (免编译)

在 NixOS 配置中启用 `lyren.cachix.org`，之后安装和更新都会直接下载预编译产物:

```nix
{
  nix.settings = {
    extra-substituters = [ "https://lyren.cachix.org" ];
    extra-trusted-public-keys = [
      "lyren.cachix.org-1:FSb2VMfURkoI4usOlwD/nMNjQgfcZfrWMt3a+YwdqOs="
    ];
  };
}
```

请不要为 Lyren 设置 `inputs.lyren.inputs.nixpkgs.follows = "nixpkgs"`，否则依赖哈希变化会导致无法命中缓存、回退到本机编译。

## 添加 flake input

在现有 `flake.nix` 中添加 Lyren:

```nix
{
  inputs.lyren.url = "github:huxint/lyren";
}
```

以下模块示例通过 `inputs` 访问 Lyren。在 `outputs` 中使用 `inputs@{ ... }` 接收所有输入，并在现有 `nixpkgs.lib.nixosSystem` 调用中传入:

```nix
specialArgs = { inherit inputs; };
```

独立 Home Manager 配置在 `home-manager.lib.homeManagerConfiguration` 中传入:

```nix
extraSpecialArgs = { inherit inputs; };
```

如果 Home Manager 作为 NixOS 模块使用，在系统配置中设置:

```nix
home-manager.extraSpecialArgs = { inherit inputs; };
```

## NixOS

在接收 `inputs` 和 `pkgs` 的系统配置模块中添加软件包:

```nix
{ inputs, pkgs, ... }:
{
  environment.systemPackages = [
    inputs.lyren.packages.${pkgs.stdenv.hostPlatform.system}.default
  ];
}
```

使用配置中的主机名重建系统:

```sh
sudo nixos-rebuild switch --flake .#your-host
```

## Home Manager

已配置 Home Manager 时，在 `home.nix` 或对应用户模块中添加软件包:

```nix
{ inputs, pkgs, ... }:
{
  home.packages = [
    inputs.lyren.packages.${pkgs.stdenv.hostPlatform.system}.default
  ];
}
```

独立 Home Manager 使用现有配置名称应用:

```sh
home-manager switch --flake .#your-user
```

如果 Home Manager 作为 NixOS 模块使用，通过 `nixos-rebuild switch` 应用系统配置。

## 桌面环境

安装包包含 `lyren` 程序、`lyren.desktop` 桌面入口和 SVG 图标，可从应用菜单或终端启动。Wayland 会话、Vulkan 驱动和 PipeWire 服务由 NixOS 系统配置提供。

使用 Home Manager 安装时，这些系统服务仍在 NixOS 配置中设置，放在 `home-manager.users` 或 `home.nix` 之外。
