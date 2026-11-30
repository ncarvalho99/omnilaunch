# OmniLaunch 1.4.0

Redesigned game details, a refreshed Theme Shop and Music experience, more flexible game ports, and improvements to startup and stability.

## Highlights
- Cinematic game details, artwork gallery and dedicated management screens.
- Refreshed Theme Shop and icon store; music collections and shared controls.
- Game Ports with a 14-platform picker, including Xbox and Xbox 360.
- Better touch navigation, localized artwork search, startup and memory resilience.

<details>
<summary>English changelog</summary>

### Game details, artwork and ports
- A redesigned full-screen game details page brings the hero image, information card, screenshots and actions together, with dedicated Gallery, artwork, Mods and Cheats screens.
- Browse and apply game covers and backgrounds; Gallery previews load in the background. Manually selected artwork is preserved, while matching, localized searches and title identification for games and homebrew have improved. Interrupted artwork or metadata updates are handled more safely.
- Mark and manage game ports with an original-platform picker covering 14 platforms, including Xbox and Xbox 360. Port metadata and artwork matching, removal of port files, and suspended homebrew recovery have improved.
- Mods list entries more accurately, including unknown ExeFS files. Typed search text is no longer written to logs.

### Theme Shop, icons and music
- Theme Shop has a refreshed layout, navigation, sorting, branding and icon store. Built-in icon previews are loaded locally; preview loading and caching are more efficient, including a bounded offline-first banner cache.
- The Music tab has separate collections and shared player controls. Music searches, download completion, metadata and library registration are more reliable; missing queue entries are removed and downloads are kept out of the automatic HOME queue.
- Animated wallpapers retry after transient decoder errors, keeping a still image visible; repeated failures leave the still image in place. Video frame buffers are reused to reduce memory churn.

### Navigation, system and performance
- Cards touch navigation better distinguishes gestures from accidental launches and accepts controller confirmation during touch. The on-screen keyboard has smoother selection, faster key submission and safer cancellation of dragged or stale touches.
- SteamGridDB searches support a language preference, localized titles and fallback searches in Classic and Cards.
- Startup and return to HOME perform less work on the critical path; backups and storage writes are better scheduled. The Storage tab is more responsive and USB storage workflows have improved compatibility with Nexus Manager.
- Safe mode is retained when switching HOME styles. Fixes address focus and screen lifecycle, Gallery re-entry, menu exit and identification of suspended homebrew.

### Stability and audio
- Improved handling of memory pressure, texture uploads and GPU resource lifetime. A failed HOME screenshot capture no longer prevents a game from launching; an older image may appear on return.
- This release excludes the previous Wii U music and sound effects. On a fresh installation, the default menu may be silent; users can supply their own music or use a theme with audio. Tutorial voice effects remain included.

</details>

<details>
<summary>Notas de atualização em português (Brasil)</summary>

### Detalhes, artes e ports de jogos
- A tela de detalhes foi redesenhada em tela cheia, reunindo imagem de destaque, informações, capturas e ações, com telas dedicadas para Galeria, artes, Mods e Cheats.
- Explore e aplique capas e imagens de fundo; as prévias da Galeria carregam em segundo plano. Artes escolhidas manualmente são preservadas, e a identificação e as buscas localizadas de jogos e homebrews foram aprimoradas. Atualizações interrompidas de artes ou metadados são tratadas com mais segurança.
- Marque e gerencie ports com um seletor de plataforma original que cobre 14 plataformas, incluindo Xbox e Xbox 360. Melhorias abrangem metadados, associação de artes, remoção dos arquivos de ports e recuperação de homebrews suspensos.
- A lista de mods identifica melhor as entradas, inclusive arquivos ExeFS desconhecidos. O texto digitado em buscas não é mais gravado nos logs.

### Theme Shop, ícones e música
- A Theme Shop ganhou layout, navegação, ordenação, identidade visual e loja de ícones renovados. As prévias dos ícones internos são carregadas localmente; o carregamento e o cache de prévias foram aprimorados, incluindo cache limitado de banners com prioridade ao conteúdo local.
- A aba Música tem coleções separadas e controles de reprodução compartilhados. A busca, a conclusão de downloads, os metadados e o registro na biblioteca ficaram mais confiáveis; faixas ausentes são removidas da fila e downloads não entram automaticamente na fila da HOME.
- Papéis de parede animados tentam se recuperar de falhas temporárias do decodificador mantendo uma imagem estática visível; após falhas repetidas, a imagem permanece na tela. A reutilização de buffers reduz o uso de memória.

### Navegação, sistema e desempenho
- A navegação por toque do Cards distingue melhor gestos de aberturas acidentais e aceita confirmação pelo controle durante o toque. O teclado virtual ganhou seleção mais suave, resposta mais rápida e cancelamento mais seguro de toques arrastados ou antigos.
- As buscas no SteamGridDB permitem escolher o idioma, usam títulos localizados e alternativas de busca no Classic e no Cards.
- A inicialização e a volta à HOME executam menos trabalho no caminho crítico; backups e gravações são melhor distribuídos. A aba Armazenamento responde melhor, e o uso de armazenamento USB com Nexus Manager ganhou compatibilidade.
- O modo seguro é preservado ao alternar estilos da HOME. Correções abrangem foco e ciclo de vida das telas, reabertura da Galeria, saída do menu e identificação de homebrews suspensos.

### Estabilidade e áudio
- Melhor tratamento de pressão de memória, envio de texturas e tempo de vida de recursos da GPU. Uma falha ao capturar a imagem da HOME não impede mais a abertura do jogo; uma imagem anterior pode aparecer na volta.
- Esta versão não inclui as músicas e os efeitos anteriores do Wii U. Em uma instalação limpa, o menu pode ficar silencioso por padrão; é possível adicionar músicas próprias ou usar um tema com áudio. Os efeitos de voz do tutorial continuam incluídos.

</details>

<details>
<summary>Screenshots</summary>

Screenshots depict third-party titles and artwork in the context of the interface; all such material belongs to its respective owners.

![Game cover gallery — Shows the artwork selection interface](https://raw.githubusercontent.com/ncarvalho99/omnilaunch/v1.4.0/screenshots/1.4.0/game-cover-gallery.jpg)

**Game cover gallery** — Shows the artwork selection interface.

![Game mod manager — Clear, legible controls for mods](https://raw.githubusercontent.com/ncarvalho99/omnilaunch/v1.4.0/screenshots/1.4.0/game-mod-manager.jpg)

**Game mod manager** — Clear, legible controls for mods.

![Original platform picker — Illustrates platform metadata selection](https://raw.githubusercontent.com/ncarvalho99/omnilaunch/v1.4.0/screenshots/1.4.0/original-platform-picker.jpg)

**Original platform picker** — Illustrates platform metadata selection.

![Icon pack store — Shows the icon catalog](https://raw.githubusercontent.com/ncarvalho99/omnilaunch/v1.4.0/screenshots/1.4.0/icon-pack-store.jpg)

**Icon pack store** — Shows the icon catalog.

![HOME and audio options — Shows layout and sound settings](https://raw.githubusercontent.com/ncarvalho99/omnilaunch/v1.4.0/screenshots/1.4.0/home-and-audio-options.jpg)

**HOME and audio options** — Shows layout and sound settings.

![Window appearance options — Shows visual customization controls](https://raw.githubusercontent.com/ncarvalho99/omnilaunch/v1.4.0/screenshots/1.4.0/window-appearance-options.jpg)

**Window appearance options** — Shows visual customization controls.

</details>


## Install or upgrade

Back up your SD card, especially `config/OmniLaunch` and the existing launcher content directory. Download `OmniLaunch-1.4.0.zip` and verify its SHA-256 against `SHA256SUMS.txt` on the release page. Power off, extract the archive to the SD card root, merge and overwrite when prompted, and boot Atmosphère. Keep your backup for rollback. For details see the [installation guide](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.0/INSTALLATION_UPGRADE_GUIDE.md).

**Instalação ou atualização:** faça backup do cartão SD, principalmente de `config/OmniLaunch` e da pasta de conteúdo do launcher. Confira o SHA-256 do ZIP, desligue o console, extraia na raiz do cartão e inicie o Atmosphère. Guarde o backup para uma eventual reversão.

## Compatibility and known limitations

- Tested on Nintendo Switch firmware 23.5.0 with Atmosphère 1.12.2; other combinations are not verified.
- The former Wii U soundtrack and effects are not included; fresh installations may be silent until you provide music or a theme with audio.
- Online artwork, metadata, shops and music services may be unavailable. Repeated wallpaper decoder failures leave a still image; supported video is H.264 up to 1920×1080 and 60 fps.
- The in-app updater does not refresh the separate Homebrew Menu Loader copy or notifier. For a complete upgrade, use the release ZIP. Memory-related errors remain possible in long or demanding sessions.
- See [known limitations](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.0/KNOWN_LIMITATIONS.md) for details.

## Credits and licenses

Thanks to PoloNX and SwitchU contributors, etonedemid (sLaunch), ad3333m and HomeNX / CardsNX contributors, Xortroll and uLaunch contributors, Atmosphère contributors, and the authors of all bundled libraries and assets. Components are licensed under GPLv3 and GPLv2; see [third-party notices](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.0/THIRD_PARTY_NOTICES.md), [GPLv3](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.0/LICENSE), and [GPLv2](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.0/LICENSE-GPLv2.txt).
