# n64-native

[English](README.md) · [Tutorial](https://fabegalo.github.io/native-projects/pt-br/tutorials/#n64-native)

O n64-native recompila o código MIPS de cartuchos de Nintendo 64 para executar o software original no PC.

<p align="center">
  <img src="docs/assets/ocarina-of-time.png" width="320" height="240" alt="Link e Navi dentro da casa de Link na Floresta Kokiri" />
  <img src="docs/launcher-library.png" width="380" alt="Biblioteca do Nintendo 64 com quatro capas de cartuchos" /><br />
  <sub>Ocarina of Time · Casa de Link e biblioteca do launcher no Windows.</sub>
</p>

## O que já funciona

A ferramenta de linha de comando inspeciona cartuchos e cria um catálogo local. A execução usa o recompilador offline e o ambiente nativo. No Windows x64, comandos programados de controle chegaram a trechos jogáveis de *Ocarina of Time* e *Star Fox 64*. Os primeiros 6.000 campos de *Ocarina of Time* rodaram em velocidade total, com janela e som, em um Ryzen 7 5700X3D ocioso com RTX 4070. Outros programas usando a CPU podem deixar a sessão lenta. Ainda falta validar o uso de controle físico e sessões mais longas em tempo real. Veja os [resultados por jogo e plataforma](STATUS.md).

[Tela de abertura de Super Mario 64](docs/assets/super-mario-64.png) após 800 milhões de instruções da CPU.

## Pacote Windows

Extraia o pacote em uma pasta gravável e abra **n64-launcher.exe**. Ele mantém uma biblioteca dos seus cartuchos e dumps de PIF opcionais, prepara os jogos e inicia as sessões; biblioteca, preparações e saves ficam na pasta `.local` do pacote. A primeira preparação busca e compila as dependências verificadas e depois acompanha a inicialização do jogo para encontrar e traduzir o código. Isso pode levar mais de dez minutos. Uma sessão que chega a um código ainda não encontrado para e pede uma nova preparação. No Windows x64, o pacote inclui Python e os shaders de GPU. A primeira preparação obtém automaticamente o Git portátil, o CMake e o LLVM que faltarem e solicita aprovação para configurar os componentes Microsoft. A GPU precisa suportar importação direta de memória do host.

O launcher busca as capas que faltam no Libretro e as guarda para uso offline. Imagens locais têm prioridade. Você pode desativar os downloads em **Configurações**.

Os pacotes Windows incluem o RetroAchievements. Entre em **Configurações → RetroAchievements → Conta** ou com `n64-native.exe achievements`. As sessões interativas usam a conta salva no modo casual. Sair da conta desativa o serviço.

## Compilar a partir do código-fonte

Use um clone Git completo, Ninja, Python 3.9.17 ou superior e um compilador C++20. Os comandos abaixo baixam o CMake e o CTest 4.5.2 da Kitware em `.local/toolchains` e verificam o arquivo com o `deps.lock.json`. Para uso offline, coloque o arquivo oficial da plataforma nessa pasta antes de começar. Substitua `game.z64` por uma imagem de cartucho autorizada nos formatos Z64, V64 ou N64.

**Windows** · Use o PowerShell. O primeiro comando instala o LLVM fixado em `.local/`. O Visual Studio C++ Build Tools e o Windows SDK fornecem apenas a biblioteca C++ e os cabeçalhos do sistema.

```powershell
python scripts/bootstrap_llvm.py
.\scripts\devshell.cmd cmake --preset release
.\scripts\devshell.cmd cmake --build --preset release
.\scripts\devshell.cmd ctest --preset release
.\.local\build\release\n64-native.exe inspect game.z64
```

**Linux ou macOS** com GCC ou Clang recente

```sh
python3 scripts/bootstrap_cmake.py --run cmake --preset release
python3 scripts/bootstrap_cmake.py --run cmake --build --preset release
python3 scripts/bootstrap_cmake.py --run ctest --preset release
./.local/build/release/n64-native inspect game.z64
```

O launcher desktop requer Qt 6.12.1 (LGPL-3.0). Execute `python scripts/bootstrap_qt.py windows-x64` com a plataforma `windows`, `linux` ou `macos` e a arquitetura `x64` ou `arm64` correspondentes. Passe `QT_PREFIX` em `-DCMAKE_PREFIX_PATH` e, no Windows ARM64, `QT_HOST` em `-DQT_HOST_PATH`. Ao trocar de kit, reconfigure com `--fresh`. Use `-DN64_LAUNCHER=ON` para exigir o launcher ou `OFF` para pulá-lo. Apenas os pacotes para Windows incluem o launcher.

O comando `inspect` mostra o cabeçalho e a identificação do cartucho em JSON. Use `import game.z64 .local/catalog` com o mesmo executável para catalogar o arquivo e `list .local/catalog` para consultar os registros. Mantenha a pasta privada porque o catálogo guarda caminhos absolutos. O arquivo do cartucho permanece em modo de leitura.

## Executar um cartucho

Comece pelo recompilador offline. Para abrir uma janela interativa, prepare o renderizador Vulkan da Original GPU e depois o adaptador SDL. Use seus próprios arquivos de cartucho e PIF. Mantenha os saves e o cache de código nativo em `.local/` privados.

<details>
<summary>Preparação do compilador, opções de inicialização e diagnóstico</summary>

No Linux x64, use uma cópia de trabalho separada e a compilação Release acima. Execute `python3 scripts/bootstrap_aot.py` e depois `python3 tests/native_aot.py Native.test_homebrew Native.test_sram_dma_and_restart Native.test_eeprom_dma_and_restart`. Nos comandos do Windows abaixo, substitua `.\scripts\devshell.cmd python` por `python3` no Linux. Mantenha as pastas de compilação e os recibos do compilador separados por sistema.

Após a compilação em Release, execute os comandos na raiz do projeto. O primeiro baixa e verifica as fontes nas revisões fixadas e compila o N64Recomp localmente. O segundo executa o homebrew original e confere cada byte do framebuffer.

```powershell
.\scripts\devshell.cmd python scripts/bootstrap_aot.py
.\scripts\devshell.cmd python tests/native_aot.py
python scripts/aot.py analyze game.z64
.\scripts\devshell.cmd python scripts/aot.py prepare game.z64
.\scripts\devshell.cmd python scripts/aot.py run game.z64
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "caminho\para\pif.bin" --passes 48
```

Por padrão, o [diagnóstico](docs/architecture.md#preparation-experiment-and-failure-conditions) pressupõe a carga inicial na entrada do cabeçalho. Com `--ipl3`, o código original de inicialização é executado após uma entrega parcial do PIF a frio. A opção `--pif` fornece os bytes da IMEM a partir de uma imagem NTSC ou MPAL de 1.984 bytes com hash verificado. Apenas a NTSC foi testada com um cartucho. O diagnóstico roda sem janela de vídeo.

O código de saída 3 indica o limite encontrado. Um breakpoint retorna 0 e exige conferir o resultado separadamente. Se aparecer `new_mapping_for_next_preparation`, a próxima execução pode compilar o código observado e recomeçar do início. `--passes` limita as tentativas automáticas a 1–64, com padrão 1. A primeira execução pode levar vários minutos. Use entradas confiáveis e mantenha `.local/aot/` privada. O cache contém traduções nativas e microcódigo observado.

</details>

<details>
<summary>Diagnóstico opcional com Original GPU</summary>

No Windows x64, este teste requer o `glslc` do Vulkan SDK 1.4.363.0 com o hash registrado e uma GPU Vulkan com importação direta da memória do computador. Após preparar o compilador AOT, compile a biblioteca local do paraLLEl-RDP e execute os testes de hardware. O diagnóstico roda sem janela e informa separadamente os comandos gráficos, as sincronizações completas e as leituras de vídeo da VI.

O Linux x64 também exige importação direta da memória pelo Vulkan. Gere `.local/aot/gpu/shaders/slangmosh.hpp` com o procedimento do Windows abaixo e coloque apenas esse arquivo no mesmo caminho relativo no Linux. Execute `python3 scripts/bootstrap_gpu.py` para verificar o SHA-256 registrado e compilar o renderizador Linux. Teste com `python3 scripts/bootstrap_cmake.py --run cmake --build --preset release --target n64-rdp-test` e `./.local/build/release/n64-rdp-test`.

```powershell
.\scripts\devshell.cmd python scripts/bootstrap_gpu.py
.\scripts\devshell.cmd cmake --build --preset release --target n64-vulkan-memory n64-rdp-test
.\.local\build\release\n64-vulkan-memory.exe
.\.local\build\release\n64-rdp-test.exe
.\scripts\devshell.cmd python tests/native_aot.py --original-gpu
.\scripts\devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "caminho\para\pif.bin" --original-gpu --passes 48
```

Use `--steps` com `run --ipl3` para limitar o diagnóstico entre 1 e 800.000.000 de instruções. O padrão é 80.000.000. Acrescente `--save-scan` a `--original-gpu` para conferir a última leitura da VI e salvar os pixels RGB sem redimensionamento em um PNG privado em `.local/aot/`. O quadro pode estar preto. Atingir o limite de instruções ainda retorna 3.

Cartuchos com SRAM de 32 KiB confirmada usam arquivos brutos em `.local/saves/<sha256-normalizado>.sra`. Uma memória nova começa zerada. Cartuchos com EEPROM de 4 Kbit confirmada usam arquivos `.eep` de 512 bytes, que começam apagados em `0xff`. O diagnóstico grava os dados escritos pelo jogo por substituição atômica ao fim da execução. Tentativas de descoberta que exigem outra compilação deixam o arquivo intacto. Cartuchos de armazenamento desconhecido param no acesso.

</details>

<details>
<summary>Sessão interativa</summary>

Após preparar o compilador AOT e o Original GPU, compile o adaptador SDL fixado com `scripts/devshell.cmd python scripts/bootstrap_session.py`. Execute `scripts/devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "caminho/para/pif.bin" --original-gpu --play`. No Linux x64, use os mesmos scripts com `python3` após instalar os pré-requisitos de compilação do SDL para seu sistema de janelas e áudio. A sessão para explicitamente diante de código ainda não preparado ou de hardware não implementado.

A janela apresenta a saída VI e o áudio estéreo da AI. Use as setas para o analógico, Z/X para A/B, Espaço para Z, Enter para Start, Q/E para L/R, WASD para o direcional e IJKL para os botões C. Controles SDL usam o analógico esquerdo, os botões inferior/esquerdo, o gatilho esquerdo, Start, os botões superiores, o direcional e o analógico direito. Fechar a janela encerra a sessão e preserva as escritas concluídas na SRAM e na EEPROM.

**RetroAchievements.** Para compilar o launcher Qt no Windows, Linux ou macOS, execute `scripts/bootstrap_achievements.py` com as revisões fixadas do [adaptador](https://github.com/fabegalo/native-achievements/tree/42862c413ccb1176c8495c46a29fd45ae7f65c5a) e do rcheevos. Configure o preset Release com `-DNativeAchievements_DIR:PATH=.local/achievements/sdk`. No Windows o script prepara as duas variantes do CRT. Use `--no-achievements` para jogar offline.

</details>

## Documentação e créditos

[Arquitetura](docs/architecture.md) · [Como contribuir](CONTRIBUTING.md) · [Segurança](SECURITY.md) · [Licença BSD-3-Clause](LICENSE) · [Avisos de terceiros](THIRD_PARTY_NOTICES.md)

Agradecimentos aos autores de N64Recomp, N64ModernRuntime, RT64, RecompFrontend, Turok 2 Recompiled, Zelda64Recomp, ares, Mupen64Plus, paraLLEl-RDP, paraLLEl-RSP, simple64 e libdragon. [Fontes e limitações da análise](docs/architecture.md#source-and-license-review). Projeto independente, sem vínculo com a Nintendo.
