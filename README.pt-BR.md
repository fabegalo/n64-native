<div align="center">

# n64-native

**Uma plataforma de pesquisa aberta para executar software original do Nintendo 64 por recompilação estática de MIPS.**

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Arquitetura](docs/architecture.md) · [Como contribuir](CONTRIBUTING.md)

</div>

> **Experimental.** A ferramenta atual identifica e cataloga imagens de cartuchos. Ainda não prepara código nativo de jogos, inicializa cartuchos ou permite jogar. Não há release pública.

## O que é o n64-native?

O objetivo é oferecer um único processo de recompilação antecipada (AOT) para software fornecido pelo usuário. A proposta é analisar código e dados do VR4300, compilar funções verificadas para o computador e executá-las com um runtime de compatibilidade compartilhado. O projeto segue o [x360-native](https://github.com/fabegalo/x360-native) e o ciclo de vida dos consoles de cartucho da família. Cada título novo deve exercitar a mesma implementação.

## Estado atual

| Alvo | Evidência |
|---|---|
| Windows x64 | Plataforma de referência. CLI em Release, testes automatizados e instalação limpa do pacote com imagens sintéticas. |
| Windows ARM64, Linux x64/ARM64, macOS Intel/Apple Silicon | Alvos nativos do CI. Consulte a [execução da revisão desejada](https://github.com/fabegalo/n64-native/actions/workflows/ci.yml) para saber quais builds e testes passaram. |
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

O inspetor reconhece as assinaturas padrão Z64, V64 e N64 independentemente da extensão. Aceita arquivos comuns de 64 bytes a 256 MiB, em palavras completas de quatro bytes. Esse limite de inspeção permite cabeçalhos sintéticos. Ele não comprova que o cartucho inicializa. Caracteres fora do ASCII exibível viram `?`. Códigos de país desconhecidos mantêm o valor numérico. Arquivos compactados, verificação de CRC, identificação do CIC, detecção de save, mapas de código e descoberta automática de dependências ficam para etapas futuras.

## Como funciona e próximos passos

A CLI e a biblioteca de conteúdo cobrem as duas primeiras das [sete fronteiras compartilhadas](docs/architecture.md). Após validação do mantenedor, o próximo passo proposto é usar um homebrew pequeno com ROM, ELF e símbolos correspondentes para testar recompilação offline. Depois vêm as validações de CPU, boot, renderização, áudio, controles e persistência. Os caminhos gráficos Original e Native devem compartilhar memória, temporização e armazenamento. A etapa com vários jogos originais virá depois, com evidências por revisão e testes de regressão genéricos.

## Contribuição e licença

Consulte [como contribuir](CONTRIBUTING.md), [segurança](SECURITY.md), [BSD-3-Clause](LICENSE) e [avisos de terceiros](THIRD_PARTY_NOTICES.md). Nunca envie conteúdo proprietário de jogos, firmware, chaves, saves ou código recompilado de jogos comerciais. Nintendo 64 é marca da Nintendo. O projeto é independente e não tem vínculo ou endosso da Nintendo.

Agradecimentos aos autores de N64Recomp, N64ModernRuntime, RT64, RecompFrontend, Turok 2 Recompiled, Zelda64Recomp, ares, Mupen64Plus, paraLLEl-RDP, paraLLEl-RSP, simple64 e libdragon. [Fontes e limitações da análise](docs/architecture.md#source-and-license-review).
