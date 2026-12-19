<div align="center">
  <img src="docs/assets/n64-native-banner.webp" alt="Arte conceitual de software de cartucho do Nintendo 64 transformado em código nativo; não é uma captura de jogo" width="100%" />

# n64-native

**Uma plataforma de pesquisa aberta para executar software original do Nintendo 64 por recompilação estática de MIPS.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Arquitetura](docs/architecture.md) · [Como contribuir](CONTRIBUTING.md)

</div>

> **Experimental.** A CLI identifica e cataloga cartuchos. Uma ferramenta de diagnóstico sem janela de vídeo executa trechos de código do VR4300 e do RSP, inclusive a inicialização do cartucho e as primeiras tarefas do jogo. Entradas roteirizadas chegam à jogabilidade em Ocarina of Time e Star Fox 64; jogar com um controle físico ainda não foi demonstrado. Não há release pública.

## O que é o n64-native?

O objetivo é oferecer um único processo de recompilação antecipada (AOT) para software fornecido pelo usuário. A proposta é analisar código e dados do VR4300, compilar funções verificadas para o computador e executá-las com um runtime de compatibilidade compartilhado. O projeto segue o [x360-native](https://github.com/fabegalo/x360-native) e o ciclo de vida dos consoles de cartucho da família. Cada título novo deve exercitar a mesma implementação.

## Estado atual

| Alvo | Evidência |
|---|---|
| Windows x64 | CLI em Release, testes de instalação limpa e diagnósticos AOT sem interface gráfica. |
| Linux x64 | CLI em Release, AOT sem janela e Vulkan por software testados no Ubuntu via WSL. |
| Windows ARM64, Linux ARM64, macOS Intel/Apple Silicon | Alvos nativos do CI. Consulte a [execução da revisão desejada](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml) para saber quais builds e testes passaram. |
| Steam Deck | Alvo Linux x64. Nenhuma sessão verificada no aparelho. |

O [estado do projeto](STATUS.md) separa compilação, testes automatizados, operação interativa, qualificação para distribuição e gameplay. Ainda não há evidências de compatibilidade comercial ou desempenho em jogos.

## Compilar a partir do código-fonte

Use um clone com o histórico Git completo, CMake 3.25 ou superior, Ninja, Python 3.9 ou superior e um compilador C++20. O versionamento, os testes e o empacotamento só usam a biblioteca padrão do Python. A CLI não depende de bibliotecas externas de runtime. As referências auditadas não estão incluídas.

**Windows** com Visual Studio C++ Build Tools e Windows SDK, no PowerShell a partir da raiz do repositório

```powershell
.\scripts\devshell.cmd cmake --preset release
.\scripts\devshell.cmd cmake --build --preset release
ctest --preset release
.\.local\build\release\n64-native.exe --version
```

**Linux ou macOS** com GCC ou Clang recente

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
./.local/build/release/n64-native --version
```

## Usar arquivos locais

Execute o binário acima com os argumentos a seguir. Substitua `game.z64` pelo caminho de um arquivo que você tem autorização para usar.

```text
n64-native inspect game.z64
n64-native import game.z64 .local/catalog
n64-native list .local/catalog
```

- `inspect` imprime um JSON com ordem dos bytes, tamanho, título, código do jogo, byte de país, região, revisão, endereço de entrada, CRCs declarados e dois hashes SHA-256. `source_sha256` identifica o arquivo. `sha256` identifica a imagem normalizada em big-endian.
- `import` mostra as mesmas informações e grava um pequeno registro JSON com o caminho absoluto. Mantenha o catálogo privado. O original só é lido e nenhuma cópia da ROM é gravada.
- `list` verifica a integridade dos registros e exibe cada identidade normalizada uma vez. O catálogo preserva caminhos históricos. Inspecione novamente o arquivo antes de confiar no conteúdo atual. O código de saída é 0 em caso de sucesso, 1 para erros de entrada ou armazenamento e 2 para uso incorreto.

### Compatibilidade e limites

O inspetor reconhece as assinaturas padrão Z64, V64 e N64 independentemente da extensão. Aceita arquivos comuns de 64 bytes a 256 MiB, em palavras completas de quatro bytes. Esse limite de inspeção permite cabeçalhos sintéticos. Ele não comprova que o cartucho inicializa. Caracteres fora do ASCII exibível viram `?`. Códigos de país desconhecidos mantêm o valor numérico. Arquivos compactados, verificação de CRC, identificação do CIC, detecção de save, mapas completos de código e descoberta automática de dependências ficam para etapas futuras.

## Como testar a recompilação offline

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

### Diagnóstico opcional com Original GPU

No Windows x64, este teste requer o `glslc` do Vulkan SDK 1.4.363.0 com o hash registrado e uma GPU Vulkan com importação direta da memória do computador. Após preparar o compilador AOT, compile a biblioteca local do paraLLEl-RDP e execute os testes de hardware. O diagnóstico roda sem janela e informa separadamente os comandos gráficos, as sincronizações completas e as leituras de vídeo da VI.

O Linux x64 também exige importação direta da memória pelo Vulkan. Gere `.local/aot/gpu/shaders/slangmosh.hpp` com o procedimento do Windows abaixo e coloque apenas esse arquivo no mesmo caminho relativo no Linux. Execute `python3 scripts/bootstrap_gpu.py` para verificar o SHA-256 registrado e compilar o renderizador Linux. Teste com `cmake --build --preset release --target n64-rdp-test` e `./.local/build/release/n64-rdp-test`.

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

### Sessão interativa

Após preparar o compilador AOT e o Original GPU, compile o adaptador SDL fixado com `scripts/devshell.cmd python scripts/bootstrap_session.py`. Execute `scripts/devshell.cmd python scripts/aot.py run game.z64 --ipl3 --pif "caminho/para/pif.bin" --original-gpu --play`. No Linux x64, use os mesmos scripts com `python3` após instalar os pré-requisitos de compilação do SDL para seu sistema de janelas e áudio. A sessão para explicitamente diante de código ainda não preparado ou de hardware não implementado.

A janela apresenta a saída VI e o áudio estéreo da AI. Use as setas para o analógico, Z/X para A/B, Espaço para Z, Enter para Start, Q/E para L/R, WASD para o direcional e IJKL para os botões C. Controles SDL usam o analógico esquerdo, os botões inferior/esquerdo, o gatilho esquerdo, Start, os botões superiores, o direcional e o analógico direito. Fechar a janela encerra a sessão e preserva as escritas concluídas na SRAM e na EEPROM.

## Contribuição e licença

Consulte [como contribuir](CONTRIBUTING.md), [segurança](SECURITY.md), [BSD-3-Clause](LICENSE) e [avisos de terceiros](THIRD_PARTY_NOTICES.md). Nunca envie conteúdo proprietário de jogos, firmware, chaves, saves ou código recompilado de jogos comerciais. Nintendo 64 é marca da Nintendo. O projeto é independente e não tem vínculo ou endosso da Nintendo.

Agradecimentos aos autores de N64Recomp, N64ModernRuntime, RT64, RecompFrontend, Turok 2 Recompiled, Zelda64Recomp, ares, Mupen64Plus, paraLLEl-RDP, paraLLEl-RSP, simple64 e libdragon. [Fontes e limitações da análise](docs/architecture.md#source-and-license-review).
