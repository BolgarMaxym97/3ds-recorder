// "How to record 3DS gameplay": the words of the article, in both languages. The recorder's figures come
// from docs/guide.md; the others' from the pages linked in the text.
const REPO = "https://github.com/BolgarMaxym97/3ds-recorder";
const DEMOS = `${REPO}/releases/download/v1.0.0`;
const CONVERTER = "https://bolgarmaxym97.github.io/3ds-recorder/";
const NTR = "https://github.com/xzn/ntr-hr";
const STREAMING = "https://wiki.hacks.guide/wiki/3DS:Wireless_streaming";
const MERKI = "https://www.merki.net/produkt/new-3ds-xl-capture-card-en/?lang=en";
const BINGU = "https://github.com/thebuginyourcode/BinguRecorder";
const CFW = "https://3ds.hacks.guide/";

export const PUBLISHED = "2026-12-26";

export const article = {
  en: {
    title: "How to record 3DS gameplay: 4 ways compared",
    description: "Record Nintendo 3DS gameplay on the console itself, by streaming to a PC, with a capture card or with a phone: what each needs, costs and can’t do.",
    link: "How to record 3DS gameplay",
    lead: "The Nintendo 3DS has no video output and no record button. There are four ways around that, and the right one depends on your console and on the games you play.",
    body: `
<p class="by">By Max Bolhar, who makes 3DS Recorder, one of the options below. The other three are described from their own documentation, linked in the text.</p>
<h2 id="short">The short answer</h2>
<ul>
<li><b>Your console has Luma3DS:</b> record on the console itself. It is free, has sound and needs no PC.</li>
<li><b>You stream live from a New 3DS:</b> send the picture to a PC over Wi-Fi with NTR.</li>
<li><b>You record DS or GBA games, or want the best quality:</b> have a capture card built in.</li>
<li><b>You don’t want to modify the console:</b> film it with a phone.</li>
</ul>
<div class="wide"><table>
<thead><tr><th></th><th>On the console</th><th>Streaming to a PC</th><th>Capture card</th><th>Phone</th></tr></thead>
<tbody>
<tr><th>Cost</th><td>Free</td><td>Free</td><td>About €240 with installation</td><td>Free</td></tr>
<tr><th>Custom firmware</th><td>Yes</td><td>Yes</td><td>No</td><td>No</td></tr>
<tr><th>PC</th><td>No</td><td>Yes</td><td>Yes</td><td>No</td></tr>
<tr><th>Old 3DS and 2DS</th><td>Up to 30 fps</td><td>3 to 7 fps</td><td>Depends on the kit</td><td>Yes</td></tr>
<tr><th>New 3DS and New 2DS</th><td>Up to 60 fps</td><td>40 to 75 fps on good Wi-Fi</td><td>Yes</td><td>Yes</td></tr>
<tr><th>Game sound</th><td>Yes</td><td>Usually by audio cable</td><td>Depends on the kit</td><td>Through the speakers</td></tr>
<tr><th>DS and GBA games</th><td>No</td><td>No</td><td>Yes</td><td>Yes</td></tr>
</tbody></table></div>

<h2 id="console">1. Record on the console itself</h2>
<p><a href="/">3DS Recorder</a> is a free app for consoles with Luma3DS 13.2 or newer. It runs in the background, saves both screens with sound to the SD card and makes an MP4 that you pick up with your phone.</p>
<ol>
<li>Install 3DS Recorder from <a href="https://db.universal-team.net/3ds/3ds-recorder">Universal Updater</a>, or scan <a href="/#install">the QR code</a> in FBI.</li>
<li>Turn the console on holding <b>SELECT</b> and switch on <b>Enable loading external FIRMs and modules</b> in the Luma menu.</li>
<li>Open 3DS Recorder once, then start your game.</li>
<li>Press <b>R + SELECT</b> to start recording and again to stop.</li>
<li>In the Gallery press <b>Y</b>, point your phone’s camera at the QR code and save the video.</li>
</ol>
<h3>What it looks like</h3>
<p>These two files came straight from consoles: <a href="${DEMOS}/demo-old3ds-mk7.mp4">Mario Kart 7 on an Old 3DS</a> (2 min 19 s, 32 MB) and <a href="${DEMOS}/demo-new3ds-re-revelations.mp4">Resident Evil Revelations on a New 3DS XL</a> (55 s, 11 MB).</p>
<h3>Where it struggles</h3>
<ul>
<li><b>The heaviest games on an Old 3DS lose frames.</b> Pokémon Ultra Moon records at about 20 fps. Yo-kai Watch gives about 28 fps on the top screen and 10 on the bottom one.</li>
<li><b>A slow SD card holds it back.</b> Both screens of a 3D game at 30 fps need about 5.4 MB/s on an Old 3DS. The app has a card test.</li>
<li><b>Recordings are large before conversion:</b> up to about 320 MB a minute in 3D games. The finished MP4 is about 25 MB a minute.</li>
<li><b>DS and GBA games can’t be recorded.</b> They run in a separate mode of the console.</li>
</ul>
<p>Another recorder that works on the console is <a href="${BINGU}">BinguRecorder</a>, a Luma3DS plugin that saves AVI files. By default it records the top screen at 10 fps, with files of roughly 9 to 12 MB a minute, which suits long sessions of slow games.</p>

<h2 id="stream">2. Stream to a PC over Wi-Fi</h2>
<p><a href="${NTR}">NTR-HR</a> sends the screens to a viewer on your computer, where OBS or another program records the window. This is the free way to go live, because the picture reaches the PC while you play.</p>
<ul>
<li><b>It is meant for the New 3DS and New 2DS.</b> Its author measured 55 to 75 fps at quality 75 and 40 to 60 at quality 90 on a New 2DS with good Wi-Fi, and 3 to 7 fps on an Old 3DS.</li>
<li><b>Wi-Fi decides the quality.</b> The author recommends an access point used by the console alone, with the PC on a cable.</li>
<li><b>Sound usually goes separately,</b> by a cable from the headphone jack to the PC. The project’s own viewer can capture sound from some games.</li>
<li><b>Some games don’t work with it,</b> and DS and GBA games can’t be streamed.</li>
</ul>
<p>The Hacks Guide Wiki has <a href="${STREAMING}">step-by-step instructions</a>.</p>

<h2 id="card">3. Have a capture card built in</h2>
<p>A 3DS capture card isn’t a box you plug in. It is a small board soldered inside the console, with a USB port added to the shell. It takes the picture before it reaches the screens, so nothing is compressed on the console and games don’t slow down. It is also the only one of these ways to get a clean picture of DS and GBA games.</p>
<p>The price is the main drawback. In December 2026 <a href="${MERKI}">Merki.net</a> asked €239 to €249 for a New 3DS XL kit with installation, plus shipping. You also need a PC next to you whenever you record.</p>

<h2 id="phone">4. Film the screen with a phone</h2>
<p>This works with any console and any game. The result is as good as your setup:</p>
<ul>
<li>Fix the phone above the console on a stand. Don’t hold it.</li>
<li>Turn off the lamp that reflects in the screens and set the console’s brightness high.</li>
<li>Switch 3D off: a camera sees it as a double picture.</li>
<li>Lock focus and exposure on the top screen.</li>
</ul>

<h2 id="youtube">Getting the video ready for YouTube</h2>
<p>The 3DS top screen is only 400 × 240 pixels, so a small file looks soft once YouTube compresses it. Make the picture bigger before you upload.</p>
<ul>
<li><b>Recorded with 3DS Recorder:</b> copy the <code>.r3d</code> file to a computer and open it on the <a href="${CONVERTER}">converter page</a>. It makes a 2× or 3× video with sharp pixels, one screen or both side by side. The file isn’t uploaded anywhere.</li>
<li><b>A 60 fps game recorded at 30:</b> <b>Smooth 60</b> on the same page draws the missing frames.</li>
<li><b>Any other source:</b> enlarge the video by a whole number (2×, 3×, 4×) with “nearest neighbour” scaling, so pixels stay square.</li>
</ul>

<h2 id="which">Which one to choose</h2>
<p>If the console already has Luma3DS, start with recording on the console: it costs nothing, and you will know in five minutes whether your game records well. For regular live streams use NTR on a New 3DS. Pay for a capture card if you make videos often, or if DS games are your subject. If you don’t have custom firmware yet, <a href="${CFW}">3ds.hacks.guide</a> explains how to install it and what the risks are.</p>
`,
    cta: "Get 3DS Recorder",
  },
  uk: {
    title: "Як записати відео з Nintendo 3DS: порівняння 4 способів",
    description: "Запис геймплею Nintendo 3DS на самій консолі, трансляцією на комп’ютер, картою захоплення або телефоном: що потрібно, скільки коштує і чого не вміє.",
    link: "Як записати відео з 3DS",
    lead: "У Nintendo 3DS немає ні відеовиходу, ні кнопки запису. Обійти це можна чотирма способами, і вибір залежить від вашої консолі та ігор.",
    body: `
<p class="by">Автор — Max Bolhar, розробник 3DS Recorder, одного з варіантів нижче. Решту три описано за їхньою власною документацією, посилання є в тексті.</p>
<h2 id="short">Коротка відповідь</h2>
<ul>
<li><b>На консолі є Luma3DS:</b> записуйте на самій консолі. Безкоштовно, зі звуком і без комп’ютера.</li>
<li><b>Ведете стрими з New 3DS:</b> передавайте картинку на комп’ютер через Wi-Fi за допомогою NTR.</li>
<li><b>Записуєте ігри для DS чи GBA або хочете найкращу якість:</b> замовте вбудовану карту захоплення.</li>
<li><b>Не хочете змінювати консоль:</b> знімайте її телефоном.</li>
</ul>
<div class="wide"><table>
<thead><tr><th></th><th>На консолі</th><th>Трансляція на ПК</th><th>Карта захоплення</th><th>Телефон</th></tr></thead>
<tbody>
<tr><th>Ціна</th><td>Безкоштовно</td><td>Безкоштовно</td><td>Близько 240 € зі встановленням</td><td>Безкоштовно</td></tr>
<tr><th>Кастомна прошивка</th><td>Потрібна</td><td>Потрібна</td><td>Ні</td><td>Ні</td></tr>
<tr><th>Комп’ютер</th><td>Ні</td><td>Потрібен</td><td>Потрібен</td><td>Ні</td></tr>
<tr><th>Old 3DS і 2DS</th><td>До 30 fps</td><td>3–7 fps</td><td>Залежить від набору</td><td>Так</td></tr>
<tr><th>New 3DS і New 2DS</th><td>До 60 fps</td><td>40–75 fps із добрим Wi-Fi</td><td>Так</td><td>Так</td></tr>
<tr><th>Звук гри</th><td>Так</td><td>Зазвичай аудіокабелем</td><td>Залежить від набору</td><td>З динаміків</td></tr>
<tr><th>Ігри для DS і GBA</th><td>Ні</td><td>Ні</td><td>Так</td><td>Так</td></tr>
</tbody></table></div>

<h2 id="console">1. Записати на самій консолі</h2>
<p><a href="/uk/">3DS Recorder</a> — безкоштовний додаток для консолей із Luma3DS 13.2 або новішою. Він працює у фоні, зберігає обидва екрани зі звуком на SD-картку й робить MP4, яке ви забираєте телефоном.</p>
<ol>
<li>Встановіть 3DS Recorder з <a href="https://db.universal-team.net/3ds/3ds-recorder">Universal Updater</a> або зіскануйте <a href="/uk/#install">QR-код</a> у FBI.</li>
<li>Увімкніть консоль із затиснутою <b>SELECT</b> і в меню Luma увімкніть <b>Enable loading external FIRMs and modules</b>.</li>
<li>Один раз відкрийте 3DS Recorder, потім запустіть гру.</li>
<li>Натисніть <b>R + SELECT</b>, щоб почати запис, і ще раз, щоб зупинити.</li>
<li>У Галереї натисніть <b>Y</b>, наведіть камеру телефона на QR-код і збережіть відео.</li>
</ol>
<h3>Який вигляд має результат</h3>
<p>Ці два файли взято просто з консолей: <a href="${DEMOS}/demo-old3ds-mk7.mp4">Mario Kart 7 на Old 3DS</a> (2 хв 19 с, 32 МБ) і <a href="${DEMOS}/demo-new3ds-re-revelations.mp4">Resident Evil Revelations на New 3DS XL</a> (55 с, 11 МБ).</p>
<h3>Де йому важко</h3>
<ul>
<li><b>Найважчі ігри на Old 3DS втрачають кадри.</b> Pokémon Ultra Moon записується приблизно з 20 fps. У Yo-kai Watch близько 28 fps на верхньому екрані й 10 на нижньому.</li>
<li><b>Повільна SD-картка стримує запис.</b> Обом екранам 3D-гри по 30 fps на Old 3DS треба близько 5,4 МБ/с. У додатку є тест картки.</li>
<li><b>До конвертації записи великі:</b> до 320 МБ на хвилину в 3D-іграх. Готове MP4 займає близько 25 МБ на хвилину.</li>
<li><b>Ігри для DS і GBA записати не можна.</b> Вони працюють в окремому режимі консолі.</li>
</ul>
<p>На самій консолі працює ще <a href="${BINGU}">BinguRecorder</a>, плагін для Luma3DS, який зберігає AVI. Типово він записує верхній екран із 10 fps, приблизно 9–12 МБ на хвилину, тож підходить для довгих сесій у неспішних іграх.</p>

<h2 id="stream">2. Передавати на комп’ютер через Wi-Fi</h2>
<p><a href="${NTR}">NTR-HR</a> передає екрани у програму-переглядач на комп’ютері, а її вікно записує OBS чи інша програма. Це безкоштовний спосіб вести стрими, бо картинка потрапляє на комп’ютер під час гри.</p>
<ul>
<li><b>Він розрахований на New 3DS і New 2DS.</b> Автор намірив 55–75 fps з якістю 75 і 40–60 з якістю 90 на New 2DS із добрим Wi-Fi, а на Old 3DS лише 3–7 fps.</li>
<li><b>Якість залежить від Wi-Fi.</b> Автор радить окрему точку доступу лише для консолі, а комп’ютер під’єднати кабелем.</li>
<li><b>Звук зазвичай іде окремо,</b> кабелем із гнізда для навушників у комп’ютер. Власний переглядач проєкту вміє брати звук із деяких ігор.</li>
<li><b>Деякі ігри з ним не працюють,</b> а ігри для DS і GBA транслювати не можна.</li>
</ul>
<p>Покрокова <a href="${STREAMING}">інструкція англійською</a> є на Hacks Guide Wiki.</p>

<h2 id="card">3. Вбудувати карту захоплення</h2>
<p>Карта захоплення для 3DS — це не коробочка, яку під’єднують збоку. Це маленька плата, яку припаюють усередині консолі, а в корпусі з’являється USB-порт. Вона бере картинку до того, як та потрапить на екрани, тому консоль нічого не стискає, а ігри не гальмують. І лише цей спосіб дає чисту картинку з ігор для DS і GBA.</p>
<p>Головний недолік — ціна. У грудні 2026 року <a href="${MERKI}">Merki.net</a> просив 239–249 € за набір для New 3DS XL зі встановленням, без доставки. І щоразу для запису поруч потрібен комп’ютер.</p>

<h2 id="phone">4. Зняти екран телефоном</h2>
<p>Підходить для будь-якої консолі та гри. Результат залежить від того, як ви все поставите:</p>
<ul>
<li>Закріпіть телефон над консоллю на штативі, не тримайте його в руках.</li>
<li>Вимкніть лампу, яка відбивається в екранах, і додайте яскравості на консолі.</li>
<li>Вимкніть 3D: камера бачить його як подвійну картинку.</li>
<li>Зафіксуйте фокус і експозицію на верхньому екрані.</li>
</ul>

<h2 id="youtube">Як підготувати відео для YouTube</h2>
<p>Верхній екран 3DS має лише 400 × 240 пікселів, тому маленький файл після стискання на YouTube стає розмитим. Збільшіть картинку перед завантаженням.</p>
<ul>
<li><b>Записано в 3DS Recorder:</b> скопіюйте файл <code>.r3d</code> на комп’ютер і відкрийте його на <a href="${CONVERTER}">сторінці-конвертері</a>. Вона зробить відео 2× чи 3× із чіткими пікселями, з одним екраном або обома поруч. Файл нікуди не вивантажується.</li>
<li><b>Гру на 60 fps записано з 30:</b> <b>Плавно 60</b> на тій самій сторінці домалює проміжні кадри.</li>
<li><b>Будь-яке інше джерело:</b> збільшіть відео в ціле число разів (2×, 3×, 4×) методом «найближчий сусід» (nearest neighbour), щоб пікселі лишилися квадратними.</li>
</ul>

<h2 id="which">Що вибрати</h2>
<p>Якщо на консолі вже є Luma3DS, почніть із запису на ній самій: це безкоштовно, і за п’ять хвилин буде видно, чи добре записується ваша гра. Для регулярних стримів візьміть NTR на New 3DS. Карта захоплення варта грошей, якщо ви часто робите відео або знімаєте ігри для DS. Якщо кастомної прошивки ще немає, на <a href="${CFW}">3ds.hacks.guide</a> описано, як її встановити і які є ризики.</p>
`,
    cta: "Встановити 3DS Recorder",
  },
};
