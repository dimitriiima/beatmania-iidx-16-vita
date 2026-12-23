# Runtime do EMPRESS MEGAMIX usado pelo port

`runtime/` tem a compilação do código do [EMPRESS MEGAMIX](https://github.com/marysiamzawka/empress-megamix) (licença MIT,
texto em [THIRD_PARTY.md](../../THIRD_PARTY.md)) que o port espera encontrar. **Não há nada do jogo aqui.**

| Arquivo | O que é |
|---|---|
| `vdisc.bin`, `vdisc.txt` | o runtime do mod (`tools/offdisc`), compilado com clang 18 e `-fno-jump-tables` |
| `preview-ui.bin` | a prévia do MOD MENU, da mesma compilação |
| `runtime_syms.txt` | endereços e nomes das funções dessa compilação |
| `megamix_image.wasm` | o lançador do mod compilado para WebAssembly: monta a memória do jogo no PC |

**Por que vai compilado:** o port se liga a funções do mod por endereço (`packs/SLPM-55221_MEGAMIX/hooks.def`). Outra versão
do compilador muda esses endereços. `runtime.sha256` guarda a soma de cada arquivo; `instalar.py` e
`tools/check_no_game_data.py` recusam qualquer outro.
