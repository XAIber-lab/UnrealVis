/**
 * build_user_study_form.gs -- genera il questionario dello studio utente.
 *
 * Il form NON si edita a mano: si edita QUESTO file e lo si riesegue. La prima cosa che fa la
 * funzione e' svuotare il modulo, quindi ogni modifica fatta nella UI di Google Forms viene
 * persa alla riesecuzione successiva. Stessa regola della tabella del corpus
 * (data/corpus/emit_supp_table.py): si rigenera, non si tocca.
 *
 * Contenuto e razionale di ogni sezione: paper/new/USER_STUDY_2026.md.
 * Lo scenario da cui i task derivano: paper/new/WORKFLOW_SCENARIO.md §2.
 *
 * Forma (2 ott 2026): quella del form vecchio -- un Task 0 di panoramica e poi un task per
 * funzione dell'app, istruzioni passo-passo, Likert a 4 e osservazioni per task. Cambia cosa si
 * chiede: ogni task chiude con almeno una domanda che ha una risposta MISURATA, non solo con
 * "sono riuscito a cliccare". Un solo dataset, il LiDAR (perche' CT e molecolare no: §3 del .md).
 *
 * Due vincoli del pacchetto, scoperti il 2 ott, che decidono le leve usate:
 *   - il pannello in alto a sinistra mostra solo gli FPS: ogni lettura e' in FPS, il frametime
 *     resta nei grafici;
 *   - la card Frustum Culling, dal pannello, NON cambia nulla sul LiDAR: il baseline la installa
 *     gia' accesa. Lo studio quindi non la usa, e lavora con la leva
 *     coerente col baseline del pannello che paga di piu' e si vede: LOD (Data_Numbers §J.2), piu'
 *     la banda senza card, che e' esattamente la condizione di §F.4;
 *   - Distance Culling e Occlusion Culling non si usano: sul LiDAR fanno sparire la tile intera
 *     (Distance: cull per componente, e la tile e' un componente solo).
 *     Neanche Lumen GI: nel dry run del 2 ott spegnerlo dava MENO FPS dall'alto, contro l'1,01x
 *     dell'ablation, e un candidato che si comporta in modo diverso su ogni macchina confonde.
 *     Con lui e' uscito il Task "due candidati": il confronto a pari costo vive nel Task 3.
 *
 * Le due PREVISIONI (prima del Task 2 e del Task 3) sono il baseline che S2 chiedeva ("missing
 * baseline"): la risposta del partecipante prima di usare lo strumento, contro quella dopo. Stanno
 * in una sezione a se', prima del task, cosi' non si risponde avendo gia' visto il risultato.
 *
 * Come si esegue (26 set 2026):
 *   script.google.com -> nuovo progetto -> incolla -> Esegui -> autorizza.
 *   Il progetto usato finora: 1f1amBBAbGqbj2A1IPVeLWXpVjwf8LbwHXYvLXt7aiQjbE3i2DpSyl7H-
 *   Gira sull'account author@example.org, che e' il proprietario del modulo.
 *
 * Atteso in Log esecuzione: ITEMS: 57  (42 domande + 10 interruzioni di sezione + 5 immagini;
 * 52 con IMAGES_FOLDER vuoto), preceduto da cinque righe IMAGE, una per immagine trovata.
 *
 * CLIMB_SECONDS = 15, fissato dall'utente il 2 ott: lo verifica il dry run (USER_STUDY_2026.md §2).
 */
function buildUnrealVisForm() {
  var FORM_ID = '1cDZzomdLdCriUo7rpH-2Rr5H98R2Yxw6Ora7jpqhsi8';
  var f = FormApp.openById(FORM_ID);

  // Immagini, una per task, come nel form vecchio (dove la main view stava nel Task 0). Si generano
  // con scripts/build_study_images.py (data/user_study/form_images/task0.png ... task4.png) e si
  // caricano in questa cartella Drive, dell'account del modulo: lo script le trova PER NOME, quindi
  // per sostituirne una basta ricaricarla col suo nome. Finiscono dentro il modulo, e chi risponde
  // non ha bisogno di accedere alla cartella. '' = form senza immagini.
  // NON aggiungerle a mano nella UI di Forms: la prossima riesecuzione le cancella.
  // Si risolvono PRIMA di svuotare il modulo: se ne manca una lo script si ferma qui, invece di
  // lasciare un form costruito a meta'.
  var IMAGES_FOLDER = '1mH7h-oOQwV0eWrSd6at0oJCqKH1m9wwq';
  var IMAGE_KEYS = ['task0', 'task1', 'task2', 'task3', 'task4'];
  var IMAGES = {};
  if (IMAGES_FOLDER) {
    // Due file per la stessa chiave (un task4.png vecchio e uno ricaricato accanto) fermano lo
    // script: prenderne uno a caso vorrebbe dire, meta' delle volte, l'immagine superata.
    var found = {};
    var files = DriveApp.getFolderById(IMAGES_FOLDER).getFiles();
    while (files.hasNext()) {
      var file = files.next();
      var fname = file.getName().toLowerCase();
      // Il Cestino resta figlio della cartella, e DriveApp lo elenca: un task4.png cancellato e
      // sostituito sarebbe contato due volte.
      if (file.isTrashed() || file.getMimeType().indexOf('image/') !== 0) { continue; }
      for (var j = 0; j < IMAGE_KEYS.length; j++) {
        if (fname.indexOf(IMAGE_KEYS[j]) === 0) {
          (found[IMAGE_KEYS[j]] = found[IMAGE_KEYS[j]] || []).push(file);
        }
      }
    }
    var missing = IMAGE_KEYS.filter(function (k) { return !found[k]; });
    if (missing.length) {
      throw new Error('Immagini non trovate nella cartella Drive: ' + missing.join(', ') +
        '. Servono file che si chiamano task0.png ... task4.png. Il modulo NON e\' stato toccato.');
    }
    var doubled = IMAGE_KEYS.filter(function (k) { return found[k].length > 1; });
    if (doubled.length) {
      throw new Error('Piu\' file per la stessa immagine: ' + doubled.map(function (k) {
        return found[k].map(function (x) { return x.getName(); }).join(' + ');
      }).join('; ') + '. Tienine uno solo (Gestisci versioni, o cestina il vecchio). Il modulo NON e\' stato toccato.');
    }
    IMAGE_KEYS.forEach(function (k) {
      IMAGES[k] = found[k][0].getBlob();
      Logger.log('IMAGE ' + k + ' <- ' + found[k][0].getName());
    });
  }

  var old = f.getItems();
  for (var i = old.length - 1; i >= 0; i--) { f.deleteItem(old[i]); }

  f.setTitle('UnrealVis Evaluation - New');
  f.setDescription(
    'You will run a ~35 minute hands-on session with UnrealVis, a laboratory for optimising interactive 3D scientific visualisation, answering the questions of each task as you go.\n\n' +
    'Every task uses the same dataset: a LiDAR scan of a city centre, 29 million points.\n\n' +
    'Download: https://drive.google.com/file/d/1zAWckU8UXVr3BJHLgddrIZQpqtCMrEWu/view?usp=sharing -- unzip it, then run UnrealVis.exe. Nothing to install.\n\n' +
    'Some questions ask for a number you read on screen. Please report it exactly as shown, even if it surprises you: those readings are the data.\n\n' +
    'Questions: author@example.org'
  );
  f.setProgressBar(true);
  f.setCollectEmail(false);

  var AGREE = ['Strongly Agree', 'Agree', 'Disagree', 'Strongly Disagree'];
  var OBS = 'Please tell us if you have any recommendations/observations.';

  function addImage(key) {
    if (!IMAGES[key]) { return; }
    f.addImageItem().setImage(IMAGES[key]).setAlignment(FormApp.Alignment.CENTER);
  }

  // Il percorso di ogni corsa registrata: uno SCRIPT eseguito coi tasti, non un volo libero. Non
  // serve codice, perche' tre cose dell'app sono gia' deterministiche:
  //   - la posa di partenza e' CAM_Street, messa dal loader (DatasetLoader.cpp), uguale per tutti
  //     e uguale alla posa di misura di §C/§F/§J;
  //   - la velocita' di volo e' costante finche' non si tocca la rotella;
  //   - il pitch si ferma a -90: "mouse giu' finche' la vista non gira piu'" e' guardare in verticale.
  // Quindi la seconda posa e' (stessa XY di CAM_Street, quota = CLIMB_SECONDS di Space, pitch -90),
  // a meno di un secondo di tenuta del tasto. Le due meta' della corsa sono le due pose della matrice,
  // e nel Task 4 il guadagno di LOD si vede aprirsi a meta' grafico, fra due plateau.
  // L'attesa non e' pedanteria: l'octree del point cloud carica nodi per circa un minuto dopo il load
  // (protocollo dell'ablation, Data_Numbers §J), e una lettura a freddo misura quello. P viene PRIMA
  // dell'attesa perche' dagli screenshot del 2 ott il grafico FPS dell'HUD sembra partire col
  // campionamento: senza P il partecipante non avrebbe niente da guardare stabilizzarsi.
  var CLIMB_SECONDS = 15;  // secondi di Space perche' tutta la tile stia a schermo; il dry run lo verifica
  var PATH =
    'a) Press P and do not move. Wait until the FPS chart (top left) stops climbing or falling: it can take up to a minute after loading.\n' +
    '   b) Stay still for 20 more seconds, then read the latest FPS value: this is the street-level reading.\n' +
    '   c) Hold Space for ' + CLIMB_SECONDS + ' seconds, without touching W A S D or the mouse wheel. Then move the mouse down until the view stops turning: you are now looking straight down at the tile.\n' +
    '   d) Wait until the FPS settles, stay 20 seconds, read the FPS: this is the reading from above. Then press Q.';
  var PATH_CHECK = 'I followed the path exactly: no movement before Space, ' + CLIMB_SECONDS + ' seconds of Space, no W A S D, looking straight down.';
  var PATH_CHECK_CHOICES = ['Yes', 'Mostly', 'No'];

  // --- Demografia. La GPU e' nuova e non e' curiosita': gli FPS dipendono dalla macchina, e senza
  //     saperla un 40 non si distingue da un 100 su un portatile piu' lento.
  f.addPageBreakItem().setTitle('About you');
  f.addMultipleChoiceItem().setTitle('What is your current position?')
    .setChoiceValues(['Bachelor Student', 'Master Student', 'PhD Student', 'Post-doc', 'Assistant Professor', 'Associate Professor', 'Full Professor', 'Industry', 'Other'])
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('How old are you?')
    .setChoiceValues(['18-24', '25-34', '35-44', '45-54', '55+'])
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('Gender')
    .setChoiceValues(['Male', 'Female', 'Other', 'Prefer not to say'])
    .setRequired(false);
  f.addScaleItem().setTitle('Your expertise in data visualisation')
    .setBounds(1, 5).setLabels('Very low', 'Very high').setRequired(true);
  f.addScaleItem().setTitle('Your experience with 3D engines (Unreal, Unity)')
    .setBounds(1, 5).setLabels('Very low', 'Very high').setRequired(true);
  f.addTextItem().setTitle('Which graphics card does your computer have?')
    .setHelpText('For example: NVIDIA RTX 3060. If you are not sure, write the computer model.')
    .setRequired(false);

  // Come si apre una corsa, letto dagli screenshot del pacchetto (2 ott): il dominio si sceglie una
  // volta all'avvio; la main view ha Select Optimization (che si chiude con Save) e Start Simulation
  // (nome + Start, nessun "Free Simulation"); il dataset si carica DENTRO la corsa, da "Select
  // Dataset to Spawn" nel pannello Helper. Il loader porta la camera a CAM_Street.
  function runSteps(cards, name) {
    return '1) Select Optimization: ' + cards + ', then Save.\n' +
      '2) Start Simulation: type the run name "' + name + '", then Start.\n' +
      '3) In the run, press "Select Dataset to Spawn" (Helper panel, top right) and load the LiDAR tile. The camera opens at street level.\n';
  }

  // --- Task 0. Solo panoramica, come nel form vecchio. Il cavo di alimentazione non e' pedanteria:
  //     Energy Saver acceso ha falsato giorni di misure nostre (memoria stato-alimentazione). Il
  //     preset resta MEASURE: HERO cambia lo shader dei punti e quindi il costo del frame.
  f.addPageBreakItem().setTitle('Task 0 - Overview')
    .setHelpText(
      'Before starting: plug your laptop into power and close other heavy applications. Both change the numbers you will read.\n\n' +
      'When UnrealVis starts, choose the Point Cloud domain and press Start. You reach the main view:\n' +
      '- Select Optimization: the catalogue. Each card describes a technique and what it is expected to pay on this data. Choose the cards for the next run, then Save.\n' +
      '- Start Simulation: type a name for the run, then Start.\n' +
      '- Analyze Performance: all your runs over time, against a threshold.\n' +
      '- Compare Charts: two runs, one against the other.\n\n' +
      'Inside a run: "Select Dataset to Spawn" (Helper panel, top right) loads the data. W A S D to move, the mouse to look around, Space / Left Ctrl to go up / down. ' +
      'P starts recording; Q saves the run and returns to the main view. The FPS chart is at the top left: higher is faster. ' +
      'Leave the preset at the bottom left on MEASURE. The panel at the bottom right describes the dataset.'
    );
  addImage('task0');

  // --- Task 1. Funzione: caricamento, run libera, HUD. Nessuna card: e' il baseline di misura
  //     (frustum gia' acceso, budget 30 M). Atteso sulla macchina di riferimento: dalla strada sopra
  //     i 90 FPS, dall'alto ~23 (Data_Numbers §J.2). La stessa scena costa 4-7 volte di piu' quando
  //     tutta la tile e' in campo: e' gia' il punto ② prima di toccare una leva.
  f.addPageBreakItem().setTitle('Task 1 - A baseline run')
    .setHelpText(
      runSteps('make sure NO optimisation is selected', 'baseline') +
      '4) Record this path:\n   ' + PATH
    );
  addImage('task1');
  f.addTextItem().setTitle('FPS at street level / from above')
    .setHelpText('Two numbers, for example: 50 / 70')
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle(PATH_CHECK)
    .setChoiceValues(PATH_CHECK_CHOICES).setRequired(true);
  f.addMultipleChoiceItem().setTitle('From the panel alone, I could tell which of the two views was more expensive.')
    .setChoiceValues(AGREE).setRequired(true);
  f.addParagraphTextItem().setTitle(OBS).setRequired(false);

  // --- Previsione 1. Prima del catalogo, perche' con la matrice nel pacchetto la card mostra la
  //     cella misurata: qui si vuole l'intuizione nuda. Stesse opzioni della scelta forzata del
  //     Task 2, cosi' prima e dopo si confrontano voce per voce. L'intuizione comune ("LOD aiuta
  //     ovunque") e' quella che la misura smentisce: 4,78x dall'alto, 1,31x dalla strada.
  f.addPageBreakItem().setTitle('Task 2 - Before you start: a prediction')
    .setHelpText('Answer this BEFORE opening the catalogue or running anything, from your own experience. There is no penalty for a wrong guess: we compare it with what you will measure.');
  f.addMultipleChoiceItem().setTitle('Level Of Detail (LOD) reduces the detail of what is far from the camera. Compared with no optimisation, where do you expect it to pay more on this city?')
    .setChoiceValues(['At street level', 'From above, with the whole tile on screen', 'About the same in both views', 'It will not pay in either view'])
    .setRequired(true);

  // --- Task 2. Funzione: catalogo + run ottimizzata. Il cuore del laboratorio:
  //     la stessa leva, sullo stesso dato, paga 4,78x dall'alto (41,68 -> 8,71 ms, ~24 -> ~115 FPS)
  //     e 1,31x dalla strada (Data_Numbers §J.2). La risposta giusta e' "From above": separa chi ha
  //     capito che il numero e' della coppia (dato, vista) da chi ha imparato "LOD e' veloce".
  f.addPageBreakItem().setTitle('Task 2 - One optimisation, two views')
    .setHelpText(
      'Before selecting it, read the Level Of Detail (LOD) card: what it does, and what it is expected to pay on this data.\n' +
      runSteps('select Level Of Detail (LOD) only', 'lod') +
      '4) Record the same path as Task 1:\n   ' + PATH
    );
  addImage('task2');
  f.addTextItem().setTitle('With Level Of Detail: FPS at street level / from above')
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle(PATH_CHECK)
    .setChoiceValues(PATH_CHECK_CHOICES).setRequired(true);
  f.addMultipleChoiceItem().setTitle('Compared with your baseline, where does Level Of Detail pay more?')
    .setChoiceValues(['At street level', 'From above', 'About the same in both views', 'It does not pay in either view'])
    .setRequired(true);
  f.addParagraphTextItem().setTitle('Why do you think that is?').setRequired(true);
  f.addMultipleChoiceItem().setTitle('The card helped me understand what Level Of Detail does, before I tried it.')
    .setChoiceValues(AGREE).setRequired(true);
  f.addParagraphTextItem().setTitle(OBS).setRequired(false);

  // --- Previsione 2. L'intuizione da mettere alla prova: "un decimo dei punti, dieci volte gli FPS".
  //     La misura dice 1,57x (Data_Numbers §F.4): il resto e' costo fisso del frame. Stesse opzioni
  //     della prima scelta forzata del Task 3.
  f.addPageBreakItem().setTitle('Task 3 - Before you start: a prediction')
    .setHelpText('Answer this BEFORE starting the task, from your own experience. There is no penalty for a wrong guess: we compare it with what you will measure.');
  f.addMultipleChoiceItem().setTitle('If you keep only one tenth of the points on screen and remove the rest, what do you expect for the FPS?')
    .setChoiceValues(['About ten times higher', 'Higher, but much less than ten times', 'About the same as with all points', 'Lower'])
    .setRequired(true);

  // --- Task 3. Funzione: la banda a due manici. Nessuna card: e' esattamente la
  //     condizione di Data_Numbers §F.4 (frustum acceso, budget 30 M, CAM_Street). Tre risposte
  //     misurate, attese ~111 / ~165 / ~174 FPS sulla macchina di riferimento:
  //     - un decimo dei punti NON da' dieci volte gli FPS: punti -10,8x, frame 1,57x, il resto e'
  //       costo fisso (Amdahl) -> "Higher, but much less than ten times";
  //     - i due decimi costano uguale dentro il rumore (6,07 contro 5,74 ms) -> "About the same";
  //     - il decimo alto tiene tetti e facciate: la banda seleziona una regione DEFINITA DAL DATO,
  //       non un campione sparso, che e' cio' che farebbe un budget uniforme (§F.6).
  f.addPageBreakItem().setTitle('Task 3 - The two-way band: where to keep the detail')
    .setHelpText(
      runSteps('make sure NO optimisation is selected', 'band') +
      'Do NOT move the camera in this task: it stays at the street-level view of our own measurements.\n' +
      '4) Press P, then wait until the FPS chart stops climbing or falling (up to a minute). Read the latest value: this is the reading with all points.\n' +
      '5) The band slider is under the FPS chart ("Elevation (Z) - percentile"). Points between its two handles stay on screen; the others are removed.\n' +
      '6) Drag the lower handle to about nine tenths of the track, leaving the upper handle at the end: only the highest tenth of the points stays. Wait until the FPS settles, then read it.\n' +
      '7) Drag the lower handle back to the start, then the upper handle down to about one tenth of the track: only the lowest tenth stays. Wait, then read the FPS again.\n' +
      '8) Press "Clear band" to bring every point back, then press Q.'
    );
  addImage('task3');
  f.addTextItem().setTitle('FPS with all points / highest tenth / lowest tenth')
    .setHelpText('Three numbers, for example: 80 / 90 / 100')
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('Keeping one tenth of the points made the FPS:')
    .setChoiceValues(['About ten times higher', 'Higher, but much less than ten times', 'About the same as with all points', 'Lower'])
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('The highest and the lowest tenth cost:')
    .setChoiceValues(['About the same', 'The highest tenth costs clearly more', 'The lowest tenth costs clearly more'])
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('What does the highest tenth keep on screen?')
    .setChoiceValues(['Roofs, facades and tall structures', 'Streets, ground and water', 'A sparse sample of the whole scene'])
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('The band let me keep the part of the data I needed and pay less for the rest.')
    .setChoiceValues(AGREE).setRequired(true);
  f.addParagraphTextItem().setTitle(OBS).setRequired(false);

  // --- Task 4. Funzione: Compare Charts + Analyze Performance (Task 4 e 6 del form vecchio). La
  //     prima domanda ha una risposta giusta solo leggendo il grafico: il guadagno di LOD si apre
  //     nella seconda meta' della corsa, quando si sale. Soglia attesa: solo "lod" sopra i 60 FPS
  //     per tutta la corsa ("baseline" cade a ~23 dall'alto). Il secondo Likert e'
  //     INVERTITO di proposito: misura i grafici come MOTIVAZIONE dello strumento.
  //     I due limiti noti sono dichiarati, non nascosti: la metrica non ridisegna da sola (2 ott,
  //     code/ui/compare_tentativi_2ott/README.md) e il chart disegna medie al secondo (R1.15).
  //
  //     LA SECONDA METRICA. Il chart offre FPS, Frame Time, CPU Load, RAM e "GPU Frame Time". CPU
  //     Load (e' tutto il sistema, via PDH) e RAM non hanno un benchmark dietro: nessun item a
  //     risposta giusta su di loro. "GPU Frame Time" ce l'ha, ma l'ETICHETTA MENTE: e' il render
  //     thread (GRenderThreadTime, PerformanceStatsLib.cpp), cioe' la CPU che prepara le draw call
  //     -- come system.tex gia' dice. L'ablation lo registra per cella (render_cpu_ms, §J): dall'alto
  //     LOD lo porta da 41,05 a 8,55 ms (4,8x), cioe' il guadagno di LOD lassu' e' SUBMISSION: meno
  //     nodi, meno draw call. Risposta giusta: "Much lower". E' il meccanismo dietro il "Why?" del
  //     Task 2, ed e' l'evidenza utente per "la posa decide quale sottosistema domina" (sec:regimepose).
  f.addPageBreakItem().setTitle('Task 4 - Reading the runs')
    .setHelpText(
      '1) Compare Charts: set Metrics to FPS on BOTH sides first, then choose the runs "baseline" (left) and "lod" (right). Drag the Explore slider along the run. To switch metric, set it on both sides and choose the two runs again: the charts do not redraw on a metric change alone.\n' +
      '2) Set Metrics to "GPU Frame Time" on both sides and choose "baseline" and "lod" again. Despite its name, in this build that metric is the render-thread time: how long the processor takes to prepare each frame for the graphics card.\n' +
      '3) Analyze Performance: each run has its own chart. Type 60 in Insert Threshold and press Apply, with the metric on FPS, and drag the Explore slider along the runs.\n' +
      '4) Save the data with the cloud button and email the saved files to author@example.org (optional, but very helpful).\n\n' +
      'Note: the charts sample once per second and draw the average of each second, so they look smoother than the FPS in the top-left panel.'
    );
  addImage('task4');
  f.addMultipleChoiceItem().setTitle('Comparing "baseline" and "lod", where does Level Of Detail pay?')
    .setChoiceValues(['About equally for the whole run', 'Mostly after I climbed above the tile', 'Mostly at the start, at street level', 'I could not tell from the chart'])
    .setRequired(true);
  f.addTextItem().setTitle('On "GPU Frame Time", seen from above: value for "baseline" / for "lod", in ms')
    .setHelpText('Two numbers, read with the slider on the second half of the runs.')
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('On "GPU Frame Time", seen from above, the "lod" run is:')
    .setChoiceValues(['Much lower than "baseline"', 'About the same as "baseline"', 'Higher than "baseline"'])
    .setRequired(true);
  f.addTextItem().setTitle('Which of your runs stayed above the 60 FPS threshold for the whole run?')
    .setHelpText('Run names, or "none".')
    .setRequired(true);
  f.addMultipleChoiceItem().setTitle('The charts told me which run was better, and at which moment.')
    .setChoiceValues(AGREE).setRequired(true);
  f.addMultipleChoiceItem().setTitle('I could have answered these questions without the charts.')
    .setChoiceValues(AGREE).setRequired(true);
  f.addParagraphTextItem().setTitle(OBS).setRequired(false);

  // --- SUS. Verbatim, invariato: e' l'ancora di comparabilita' con la letteratura, e questo
  //     blocco e' anche il testo che va nel supplemental per chiudere R2.9.
  f.addPageBreakItem().setTitle('System Usability Scale')
    .setHelpText('1 = strongly disagree, 5 = strongly agree.');
  var SUS = [
    'I think that I would like to use this system frequently.',
    'I found the system unnecessarily complex.',
    'I thought the system was easy to use.',
    'I think that I would need the support of a technical person to be able to use this system.',
    'I found the various functions in this system were well integrated.',
    'I thought there was too much inconsistency in this system.',
    'I would imagine that most people would learn to use this system very quickly.',
    'I found the system very cumbersome to use.',
    'I felt very confident using this system.',
    'I needed to learn a lot of things before I could get going with this system.'
  ];
  for (var k = 0; k < SUS.length; k++) {
    f.addScaleItem().setTitle(SUS[k]).setBounds(1, 5)
      .setLabels('Strongly disagree', 'Strongly agree').setRequired(true);
  }

  f.addPageBreakItem().setTitle('Anything else');
  f.addParagraphTextItem()
    .setTitle('Anything that broke, confused you, or that you would change?')
    .setRequired(false);

  Logger.log('ITEMS: ' + f.getItems().length);
  Logger.log('EDIT: ' + f.getEditUrl());
  Logger.log('LIVE: ' + f.getPublishedUrl());
}
