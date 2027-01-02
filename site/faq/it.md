<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- The FAQ in Italian: as en.md, which says how to add an item -->

## RadioFoundry può rendere inutilizzabile la mia radio?

No. RadioFoundry non tocca mai il bootloader né la calibrazione di fabbrica. Dovresti sempre poter avviare il bootloader con la sequenza di tasti della tua radio e caricare il firmware di fabbrica. [Altro](../../docs/user/02-installing.md#going-back-to-the-stock-firmware)

## RadioFoundry avrà P25 Fase 2?

No. I chip di queste radio non possono trasmettere né ricevere la modulazione della Fase 2 (H-CPM e H-DQPSK). Gestiscono i modi FSK a 4 livelli: DMR, P25 Fase 1 e NXDN. Lo stesso vale per TETRA.

## RadioFoundry farà 700 o 800 MHz?

No. Il firmware supporta le gamme di TX e RX per cui è stata costruita ogni radio. [Altro](../../docs/user/23-radios.md)

## Ma mi servono Fase 2 e 700/800 MHz per il sistema di servizio pubblico della mia zona

Queste radio sono progettate come radio radioamatoriali, e nella maggior parte dei paesi non è legale trasmettere con esse fuori dalle bande radioamatoriali. La scansione è secondaria: siamo contenti che aiuti alcuni, ma non è lo scopo del progetto.

## Un fork dice di fare 700/800 MHz, o di scansionare molto più veloce

I filtri passa-banda di ogni radio rendono sordo il ricevitore poco fuori dalla sua gamma di progetto, e trasmettere fuori da essa può danneggiare l'amplificatore di potenza. Per la scansione a banda larga un SDR è la scelta migliore.

## Perché i canali di servizio pubblico devono essere solo RX?

Un sistema trunked può registrare la tua radio senza che tu lo sappia, e poi la rileva come radio illegale. Abusi ripetuti potrebbero portare a ordini di rimozione contro RadioFoundry. **Non programmare mai un canale di servizio pubblico per trasmettere.**

## Perché RadioFoundry scansiona più lento di un fork?

La sua velocità di scansione funziona su ogni radio e in ogni modo, e la stiamo regolando per ogni radio sul banco SDR. Alcune scansioni veloci viste nei fork saltano una chiamata per due o tre passaggi, o si fermano solo quando inizia la voce. La nostra si ferma al primo passaggio, sulle intestazioni della chiamata, così non si perde nulla. [Altro](../../docs/user/12-scan.md)

## Come faccio qualcosa su un fork di RadioFoundry?

Chiedi al sito di quel fork. Supportiamo il firmware principale di RadioFoundry e non abbiamo informazioni sui fork. Siamo contenti che si facciano fork, e speriamo che restituiscano le loro aggiunte al progetto.

## Perché RadioFoundry non aggiunge una funzione che ha un fork?

Alcune aggiunte dei fork hanno problemi di brevetti, legali o di trade dress: codec, schermate che imitano prodotti di aziende note per le cause legali, strumenti per manomettere le radio. Rispettiamo la legge statunitense e non rischieremo ordini di rimozione. [Altro](../../docs/user/21-faq.md)

## La radio è in un'altra lingua dopo un aggiornamento

Premi Menu, poi 7 (Impostazioni), 2 (Schermo) e Su una volta per arrivare a Lingua, l'ultima riga. Premi OK e scegli Italiano. La scelta Lingua della radio nel programma di installazione web imposta la lingua con cui parte la radio, e un ripristino di fabbrica torna a quella. [Altro](../../docs/user/17-settings.md#display-key-2)

## Il programma di installazione non trova la radio

La radio non è nel bootloader, oppure il cavo USB serve solo a caricare. Spegni la radio, tieni premuti i tasti del bootloader e accendila; lo schermo resta spento. Prova un altro cavo o un'altra porta USB. Su Windows il bootloader può richiedere il suo driver. [Altro](../../docs/user/20-troubleshooting.md#installing)

## Quando programmo la radio, la scelta della porta seriale non si apre o non elenca la mia radio

Chiudi ogni altro programma che possa avere la porta aperta (un CPS, qdmr, un programma per hotspot, un'altra scheda del browser). Verifica che il computer elenchi la porta come porta seriale (su Windows, in Gestione dispositivi). Una radio in modalità rete USB non compare: usa Passa la radio a USB seriale nella pagina, che la mette in modalità seriale fino al riavvio. I cavi con chip FTDI, CP210x e Prolific originali funzionano meglio. I cavi CH340 possono essere inaffidabili per backup e installazioni, e l'installer avvisa quando li trova. Il driver Prolific per Windows disattiva i chip contraffatti, e molti cavi venduti online per queste radio li usano. [Altro](../../docs/user/20-troubleshooting.md#everyday-use)

## Lo schermo resta spento dopo l'installazione

La radio è ancora nel bootloader. Spegnila e riaccendila senza tenere premuto alcun tasto. [Altro](../../docs/user/20-troubleshooting.md#installing)

## La radio resta in modalità aggiornamento

Scegli Radio bloccata in modalità aggiornamento nel programma di installazione web e seleziona la radio. La riavvia o dice cosa fare. Se nulla risponde, togli la batteria per qualche secondo. [Altro](../../docs/user/02-installing.md#if-something-goes-wrong)

## Se RadioFoundry non mi piace, posso tornare indietro?

Sì. Durante l'installazione il programma esegue il backup della radio e del suo codeplug originale, e Ripristina rimette il firmware originale a partire dal file del firmware del produttore. Conserva una copia di quel file. RadioFoundry non cancella mai il bootloader di fabbrica, quindi come ultima risorsa puoi sempre avviarlo a mano e caricare il firmware di fabbrica. [Altro](../../docs/user/02-installing.md#going-back-to-the-stock-firmware)

## Come arrivo al VFO?

In tre modi: Menu, 4 (Zone), dove il VFO è la prima riga; un tasto laterale con la funzione VFO/Canale in Impostazioni > Tasti (o il tasto VFO/MR se la radio lo ha); oppure * e poi 4 (Su VFO) su un canale, che copia il canale nel VFO. [Altro](../../docs/user/07-channels-zones-vfo.md#the-vfo)

## Ho difficoltà a raggiungere il mio hotspot o un ripetitore in particolare in DMR

RadioFoundry usa la calibrazione di frequenza di fabbrica della radio, e gli hotspot sono molto sensibili alla frequenza. Se la tua radio è un po' fuori frequenza, regola Impostazioni > Avanzate > Trim freq., sulle radio che lo hanno. Misura prima l'errore, meglio con un SDR calibrato, un frequenzimetro o il test BER di un hotspot, e inseriscilo con il segno invertito. [Altro](../../docs/user/17-settings.md#advanced-last-row)

## RadioFoundry supporta i modi dati?

Sì. Oltre al packet analogico (APRS e un TNC KISS), RadioFoundry invia dati DMR nativi: messaggi di testo compatibili con le radio DMR commerciali e dati IP con le intestazioni UDP compresse ETSI. Il plug-in gratuito takRF per ATAK ti mette in aria in pochi secondi con il cavo di programmazione e un economico cavo USB OTG per telefono o tablet. [Altro](https://takrf.com/dmr)

## Quali cavi servono per i dati DMR?

Solo il cavo di programmazione della radio. Per collegarlo a un telefono o tablet Android, aggiungi un comune cavo USB OTG. [Altro](https://takrf.com/dmr)

## Il trunking DMR Tier III non mi funziona

È stato provato con veri ripetitori Tier III RadioFoundryGateway, hotspot duplex e simulatori software, con le implementazioni del protocollo confrontate e convalidate su catture di pacchetti di sistemi Tier III commerciali. Apri una segnalazione con i dettagli: il sistema, i suoi canali di controllo e di traffico, le impostazioni del sistema nel codeplug e cosa mostra la radio, con le informazioni di supporto dalla pagina Supporto. [Altro](../../docs/user/09-dmr.md#trunked-systems)

## Una radio solo FM può fare DMR o gli altri modi digitali?

In generale, no. Non ha i chip necessari. [Altro](../../docs/user/23-radios.md)

## Le chiamate DMR compaiono, ma non c'è audio

Lo schermo dice «Niente codec: voce off»: la radio non ha un codec utilizzabile. Reinstalla con il file del firmware originale della tua radio. [Altro](../../docs/user/02-installing.md#no-codec-no-codec-voice-off)

## Una chiamata mostra «Altro TG: non riprodotto»

Il gruppo di conversazione non è la destinazione del canale né è nella sua lista di ascolto. Premi Monitor, oppure aggiungi il gruppo alla lista dei gruppi RX del canale. [Altro](../../docs/user/20-troubleshooting.md#everyday-use)

## Le impostazioni tornano ai valori predefiniti

La radio ha trovato dati di un altro firmware dove RadioFoundry salva le impostazioni, e non li cancella da sola. [Altro](../../docs/user/20-troubleshooting.md#settings-are-not-kept)

## La radio si è riavviata da sola

Guarda Impostazioni > Avanzate > Log crash e includi le sue righe nella segnalazione insieme alle informazioni di supporto. [Altro](../../docs/user/17-settings.md#crash-log)
