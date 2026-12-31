# Notas do port (PS1 -> Dreamcast)

## Desenho
- **Texturas**: bytes crus da VRAM do PS1 viram texturas VQ (o CLUT vira livro de códigos); conversão quase de graça.
- **Quadro no PVR, não na VRAM do PS1**. Consequências, todas vistas no jogo:
  - Caixa de aviso pintada sobre a tela anterior: `hold_draw` reenvia a lista de vértices da última cena cheia, com o z encolhido para trás de tudo.
    Não usar o quadro pronto como textura: ele fica na área de 32 bits e a textura lê a de 64 (bancos intercalados).
  - Pausa: o jogo copia um buffer para o outro (GP0 80h) e a CPU escreve a caixa. `rdr_copy` entra em `s_pause`; o fundo é a
    última cena e da VRAM sai só o retângulo escrito. O laço da pausa troca de tela ~6x por vblank: `pause_skip` limita a 20/s.
  - "NFS loading": apagado com retângulo 60h de 1023x256; os gigantes também vão para a VRAM (`rdr_rect`).
- **Filmes**: STR decodificado nativo, YUV pelo conversor do PVR. Tela dividida: recorte por software em `clip_put`.
- `__SH4__` não existe neste GCC: usar `__sh__`.
## Geometria corrigida (PGXP), `src/pgxp.*`, `z_set` e `cut_ring` em `src/pvr.c`
- A GTE guarda cada vértice projetado com fração de pixel e profundidade, numa tabela indexada pela palavra XY que o jogo recebe.
  O renderer reencontra o vértice por essa palavra. Medido no PC: ~95 % dos polígonos 3D acham todos; o resto é o fundo do céu.
- **Duas escalas**: o jogo projeta o cenário em 1/4 da escala e refaz os próximos em escala cheia com matriz identidade. Sem igualar
  (`pg_scale`), 13 % dos quadriláteros saíam com um canto 4x mais perto (postes tortos). `w_fix` cuida do canto que coincide com
  outro vértice no mesmo pixel.
- **Perspectiva pelo PVR**: ele só corrige se z = k/w, mas o z aqui é a ordem de pintura. Um z contínuo por polígono estoura (2^78 num
  quadro, camadas do capô). Solução: cortar em faixas de profundidade, todas no mesmo intervalo de z; exato e cabe em 2^36.
  Dividir em grade com z fixo ficou serrilhado e mais lento.
- Limites vêm do Flycast (profundidade = log2(1 + 1e5 z) / 34). `pvr_set_zclip(1e-12)`: o plano de fundo do KOS (1e-4) cobria o
  quadro levado junto na pausa.
- NCLIP quase nulo é refeito com as frações, para não sumir polígono fino.
- Custo a 120 MHz no Flycast, mesma corrida: 33,5 -> 28,1 fps. Desliga no menu inicial ("GEOMETRIA SEM CORRECAO").
## Costuras de texturas e leitura na corrida

- As posições de tela vêm dos pacotes da GPU do PS1. Usar a posição fracionária do PGXP por polígono fazia duas faces
  que compartilham uma aresta discordarem sobre sua posição. A profundidade recuperada continua na interpolação da textura.
- Texturas com recortes de transparência ou polígonos com mistura usam amostragem pontual. Nas regiões opacas sem
  repetição, o filtro parte dos centros dos texels válidos para evitar amostras vizinhas no atlas.
- A música `.MUS` da corrida usa um anel PCM nos canais do AICA. A decodificação de ADPCM continua no SH-4. O XA de filmes
  tem seus próprios canais.
- O leitor preenche um bloco separado em segundo plano e publica o resultado no cache. A leitura sequencial antecipa
  o próximo bloco assim que detecta continuidade. As esperas por blocos ausentes ainda aparecem nos logs.
- No teste de perseguição em Hometown a 120 MHz, a mediana foi 26 FPS antes e 26,5 FPS depois, com cinco esperas de
  disco em cada versão. A medição não indica ganho de velocidade nem confirma a origem das travadas no hardware.

## Beta 4
- A build padrão usa uma lista do PowerVR com ordenação manual. O Z serve à perspectiva dos UVs. Isso elimina a
  subdivisão por faixas no caminho principal e as junções de rasterização que ela produzia no asfalto. Em polígonos
  cujo desvio estimado cabe na tolerância, a mesma profundidade nos vértices preserva a interpolação linear.
- A caixa de pausa usa dois retângulos de 256 × 128 pixels reservados no boot. O cenário congelado conserva suas
  texturas. A beta 3 tentava alocar 512 KiB durante a pausa e podia ficar repetindo a tentativa em VRAM fragmentada.
- Blocos ausentes de `NFS3.PAK` são solicitados à thread de disco. O próximo poll pode entregá-los ao jogo depois de
  prontos, sem avançar prematuramente o setor. O leitor de filmes continua com a leitura síncrona.
- Com `DC_HITCH` e `DC_LOG`, o log conta quadros acima de 50 ms e 75 ms e registra, no maior intervalo do período,
  os tempos de lista de desenho, disco, envio ao AICA e espera pelo PVR. Use esses contadores com o mesmo roteiro
  de jogo para comparar versões.

## Beta 5
- As telas de 512 pixels, os filmes e os menus usam as listas opaca, punch-through e translúcida convencionais. Na corrida,
  a lista do HUD sinaliza o uso do caminho ordenado. As duas configurações convivem no mesmo PowerVR e a pausa conserva o
  modo da cena congelada. A beta 4 tornava as telas de menu pretas também no Flycast, apesar de aceitar o controle.
- Em corrida, o PGXP do port usa as posições fracionárias obtidas na projeção da GTE. Cada XY tem uma posição consistente
  durante a cena. A profundidade recuperada continua no interpolador de perspectiva do PowerVR. Este port associa vértices
  pelas coordenadas projetadas, uma aproximação da associação feita pelo DuckStation.
- A controladora do CD consulta e copia um setor do cache em uma só operação. Um bloco ausente é solicitado à thread do
  disco, que também resolve as tentativas em caso de leitura ruim. O avanço do setor acontece só depois da entrega.
  Filmes e leituras diretas mantêm a operação síncrona.
- O perfil inclui o deslocamento e o tempo das leituras em segundo plano. Em Hometown, os logs que passaram dos 40 segundos
  de corrida não registraram uma carga grande de mapa no ponto relatado. Essa medição foi feita no Flycast.

## Tempo e interrupções
- `rt_poll` a cada 2000 desvios. Na pausa o envio palavra a palavra mascara interrupções: a escrita em I_MASK com algo pendente
  zera `g_poll_budget`. Sem isso o jogo recebia 5 vblanks por segundo. GP0 palavra a palavra é juntado em blocos de 64.
- Pausa de 14 ticks entre operações do memory card (`f_800a1b0c`) trocada por 1 em `split_gen.py`.
## Tradução
- Tabela de saltos 8004FB7C tinha 4 alvos perdidos (erro também na base): `translate.py` acrescenta 80050038, 80050128,
  8005047c, 80050ac8. `audit_jumps.py` e `audit_ptrs.py` conferem as demais.
## Som, vibração e save
- **Fim de voz pelo tempo, nunca por `snd_is_playing`**: no AICA real o KYONB continua ligado depois que a amostra acaba (o Flycast
  desliga). Na tela RACE o jogo espera o ronco do motor terminar antes de carregar: no console ficava preso ali. `aica.c` conta as
  amostras tocadas. `-DDC_FIM_ANTIGO` imita o defeito no Flycast.
- SPU em canais fixos do AICA; XA em fluxo. Vibração calculada da queda de velocidade (o jogo não manda comandos).
- Cartão de 128 KB comprimido (~1 KB, 3 blocos) em `NFS3_DC.SAV`.
## Medidas (Flycast com SH-4 a 120 MHz, próximo do console)
- Sem a correção de geometria: corrida 28-45 fps; perseguição 28-45; tela dividida com 4 carros 15-20; menus 38-60.
## Pendente
- Volume de ouvido. Pausa em tela dividida leva ~2 s para abrir (leitura do disco).

## Beta 6 — travadas na corrida (31/12/2026)

**Confirmado no Dreamcast real**: umas 4 corridas seguidas sem travar. A beta 6 mudou as três coisas abaixo juntas; não foi medido no
console quanto cada uma pesou.

- Cenário: corrida normal, Redrock Ridge, "full grid" (8 carros). Roteiro do Flycast em `docs/roteiros/corrida_grid_completo.txt`; toques de menu de 10 campos
  (o menu roda a ~14 quadros/s e perde os de 5).
- **Disco não era a causa provável**: com 300 ms a mais por bloco (`-DDC_CDLAT=300`) nenhum quadro da corrida esperou o disco. Só o
  carregamento e a passagem para a corrida esperam.
- **VRAM**: cheia em ~8 s (4 KB livres). O `pvr_mem_*` do KOS guarda os cabeçalhos na própria VRAM, e `pvr_mem_available()` percorre
  tudo: até 226 mil leituras em 2 s, 21 mil num quadro. Trocado por `vm_malloc/vm_release` (`src/pvr.c`), com o controle na RAM: 0
  leituras. `-DDC_VRAM_KOS` volta ao antigo. O Flycast não cobra o tempo dessas leituras; o ganho só aparece no console.
- `convert_vq` mais rápido (166 → 148 us/KB nesse cenário). Cache de disco de 12 para 48 blocos (3 MB); RAM livre cai de 5,5 para 3,2 MB.
- Medido a 120 MHz, ~93 s de corrida, antigo → novo: quadros > 45 ms 260 → 262, > 60 ms 78 → 72, pior 83 → 75 ms.
- Diagnóstico na tela (`g_diag`, menu "MOSTRAR TRAVADAS"): as letras da BIOS são copiadas para a RAM no início, porque a fonte fica no
  mesmo barramento do GD-ROM e desenhar com `bfont` durante uma leitura trava o jogo.
- `-DDC_LOG -DDC_HITCH`: linhas `[QUADRO]`, `[ESPERA]`, `[DISC]`; resumo com `tools/engasgos.py <nome>`.
