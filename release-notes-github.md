# OmniLaunch 1.4.1

Update for OmniLaunch 1.4.0.

**Maintenance and Reliability Update.** Reworks uninstall, reinstall and interrupted updates so stale operations cannot replay over a new installation, improves artwork acquisition for Metro and Cards, keeps cancelled or stale artwork from replacing the right cover, and makes the menu and Cards updater reject packages that are not meant for distribution. Fresh installations start silent by default after the Wii U recordings were removed; the menu and Cards updater requires the published `sha256:` checksum format, while the Manager verifies the published digest when GitHub provides it.

If you encounter any bugs, please report them directly to the developer on Telegram at https://t.me/ncarvalho99 with your console logs (`/config/OmniLaunch/menu.log`).

## English

### Returning to HOME
- **Menu restart loop fixed**: a graphics fault could make the menu restart repeatedly and enter Safe Mode right after start-up or when returning to HOME with homebrew suspended. The window glass effect looks the same as before.

### Installation, updates and recovery
- **Full uninstall and clean reinstalls**: uninstalling removes the product's files and returns HOME to stock while leaving unrelated homebrew and user files alone. An interrupted removal is cancelled safely when the launcher is reinstalled or rewritten, so it cannot delete the new installation.
- **Interrupted operations stay contained**: removal and update records are tied to the installation and confirmation that created them. Unreadable or inconsistent state stops destructive work instead of guessing, and an accepted update keeps retrying its leftover cleanup after a reboot without restoring the old version.
- **Safer retired audio cleanup**: updates remove the retired Wii U sound recordings only when they are the original unmodified files; custom replacements are preserved.

### Updates and package checks
- **Non-distributable packages refused**: the menu and Cards updater now rejects development or otherwise non-distributable packages before staging them.
- **Explicit checksum format**: the menu and Cards updater requires the published `sha256:<digest>` form; the Manager accepts that same published form and verifies the digest when GitHub provides one.

### Artwork
- **Metro and Cards artwork**: expanding a Metro tile now requests artwork using the same title and size it displays, and marked game ports now acquire artwork that appears in Metro and Cards.
- **Correct artwork after cancellation**: cancelling a decode or editing a title's search input, platform or custom name now prevents the old job from publishing stale artwork; cache files are staged per job and only published when the title still matches.
- **Less repeated work**: artwork already refreshed in a run is no longer decoded twice, and repeated decode failures retry a bounded number of times before falling back to the placeholder.

### Audio
- **Silent fresh installs**: fresh installations start silently by default (the former proprietary Wii U recordings are not included), while tutorial sounds and your own music or audio-enabled themes continue to work.

### General
- **Version identity**: the menu, manager and update package now report OmniLaunch 1.4.1.

## Português

### Retorno ao HOME
- **Reinícios repetidos do menu corrigidos**: uma falha gráfica podia fazer o menu reiniciar várias vezes e entrar no Modo de Segurança logo após ligar ou ao voltar para o HOME com um homebrew suspenso. O efeito de vidro das janelas continua igual.

### Instalação, atualizações e recuperação
- **Desinstalação completa e reinstalação limpa**: desinstalar remove os arquivos do produto e devolve o HOME ao original, sem tocar em homebrews e arquivos pessoais não relacionados. Uma remoção interrompida é cancelada com segurança quando o launcher é reinstalado ou reescrito, então não pode apagar a nova instalação.
- **Operações interrompidas ficam contidas**: registros de remoção e atualização ficam ligados à instalação e à confirmação que os criou. Estado ilegível ou inconsistente interrompe o trabalho destrutivo em vez de adivinhar, e uma atualização aceita continua tentando limpar o que sobrou depois de reiniciar, sem restaurar a versão antiga.
- **Limpeza mais segura de áudios retirados**: atualizações removem as gravações de som do Wii U retiradas apenas quando são os arquivos originais sem modificação; substituições personalizadas são preservadas.

### Atualizações e pacotes
- **Pacotes não distribuíveis recusados**: o atualizador do menu e do Cards agora recusa pacotes de desenvolvimento ou de outra forma não distribuíveis antes de prepará-los.
- **Formato de checksum explícito**: o atualizador do menu e do Cards exige a forma publicada `sha256:<resumo>`; o Manager aceita essa mesma forma publicada e verifica o resumo quando o GitHub o fornece.

### Artes
- **Artes no Metro e no Cards**: expandir um bloco do Metro agora busca arte usando o mesmo título e tamanho que ele exibe, e ports de jogos marcados agora obtêm arte que aparece no Metro e no Cards.
- **Arte correta após cancelamento**: cancelar uma decodificação ou editar a busca, a plataforma ou o nome personalizado de um título agora impede que o trabalho antigo publique arte desatualizada; arquivos de cache são preparados por trabalho e só são publicados quando o título ainda corresponde.
- **Menos trabalho repetido**: artes já atualizadas em uma mesma execução não são decodificadas duas vezes, e falhas repetidas de decodificação tentam novamente um número limitado de vezes antes de usar a imagem substituta.

### Áudio
- **Instalações novas em silêncio**: instalações novas começam em silêncio por padrão (as antigas gravações proprietárias do Wii U não estão incluídas), enquanto os sons do tutorial e suas próprias músicas ou temas com áudio continuam funcionando.

### Geral
- **Identidade da versão**: o menu, o gerenciador e o pacote de atualização agora informam OmniLaunch 1.4.1.

## Install or upgrade / Instalação ou atualização

Back up your SD card, especially `config/OmniLaunch` and `atmosphere/contents/0100000000001000`. Download `OmniLaunch-1.4.1.zip`, compare its SHA-256 with `SHA256SUMS.txt`, power off, extract the archive to the SD card root, allow overwriting and boot Atmosphère. See the [installation guide](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.1/INSTALLATION_UPGRADE_GUIDE.md).

Faça backup do cartão SD, principalmente de `config/OmniLaunch` e `atmosphere/contents/0100000000001000`. Baixe `OmniLaunch-1.4.1.zip`, confira o SHA-256 com `SHA256SUMS.txt`, desligue o console, extraia na raiz do cartão, permita sobrescrever e inicie o Atmosphère. Veja o [guia de instalação](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.1/INSTALLATION_UPGRADE_GUIDE.md).

## Known limitations / Limitações conhecidas

See / Veja: [KNOWN_LIMITATIONS.md](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.1/KNOWN_LIMITATIONS.md).

## Credits and licenses

Thanks to PoloNX and SwitchU contributors, etonedemid (sLaunch), ad3333m and HomeNX / CardsNX contributors, Xortroll and uLaunch contributors, Atmosphère contributors, and the authors of all bundled libraries and assets. Components are licensed under GPLv3 and GPLv2; see [third-party notices](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.1/THIRD_PARTY_NOTICES.md), [GPLv3](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.1/LICENSE), and [GPLv2](https://github.com/ncarvalho99/omnilaunch/blob/v1.4.1/LICENSE-GPLv2.txt).
