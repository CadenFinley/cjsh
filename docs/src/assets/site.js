const search = document.querySelector(".md-search")
const query = search.querySelector(".md-search__input")
search.setAttribute("aria-label", "Search documentation")
for (const toggle of document.querySelectorAll("button[data-toggle]")) {
  toggle.addEventListener("click", () => {
    document.getElementById(toggle.dataset.toggle).click()
    if (toggle.dataset.toggle === "__search") query.focus()
  })
}

// Material treats the first search label as the opener. Our first label is the backdrop.
search.addEventListener("click", event => {
  if (!event.target.matches(".md-search__overlay, .md-search__scrollwrap, .md-search__output")) return
  const toggle = document.getElementById("__search")
  if (!toggle.checked) return
  event.preventDefault()
  event.stopPropagation()
  if (search.contains(document.activeElement)) document.activeElement.blur()
  toggle.click()
}, true)

const drawer = document.querySelector("#__drawer")
drawer.addEventListener("change", () => {
  const target = drawer.checked ? ".manual" : "header"
  document.querySelector(target + ' [data-toggle="__drawer"]').focus()
})

// Material wraps each copy button in a navigation landmark.
document$.subscribe(() => {
  for (const actions of document.querySelectorAll(".md-code__nav")) {
    actions.setAttribute("role", "presentation")
  }
})

const backToTop = document.querySelector(".back-to-top")
function updateBackToTop() {
  backToTop.hidden = window.scrollY < window.innerHeight
}
window.addEventListener("scroll", updateBackToTop, { passive: true })
window.addEventListener("resize", updateBackToTop)
updateBackToTop()

const reducedMotion = window.matchMedia("(prefers-reduced-motion: reduce)")
backToTop.addEventListener("click", () => {
  document.querySelector(".wordmark").focus({ preventScroll: true })
  window.scrollTo({ top: 0, behavior: reducedMotion.matches ? "instant" : "smooth" })
  updateBackToTop()
})

const showcase = document.querySelector(".showcase")
if (showcase) {
  const terminal = showcase.querySelector(".terminal")
  const playback = showcase.querySelector(".playback")
  const dialog = showcase.querySelector("dialog")
  const frame = showcase.querySelector(".demo-frame")
  const actions = showcase.querySelector(".demo-actions")
  const tabs = showcase.querySelector('[role="radiogroup"]')
  const earlier = showcase.querySelector(".scroll-left")
  const more = showcase.querySelector(".scroll-right")
  const caption = showcase.querySelector(".demo-info p")
  let selected = showcase.querySelector("input:checked")
  let paused = reducedMotion.matches
  // Start paused recordings on a frame that shows the command.
  let position = paused ? Number(selected.dataset.poster) : 0

  function updateArrows() {
    earlier.disabled = tabs.scrollLeft <= 1
    more.disabled = tabs.scrollLeft + tabs.clientWidth >= tabs.scrollWidth - 1
  }

  earlier.addEventListener("click", () => tabs.scrollBy(-tabs.clientWidth * .8, 0))
  more.addEventListener("click", () => tabs.scrollBy(tabs.clientWidth * .8, 0))
  tabs.addEventListener("scroll", updateArrows)
  new ResizeObserver(updateArrows).observe(tabs)
  document.fonts.ready.then(updateArrows)

  function updatePlayback() {
    playback.children[0].hidden = paused
    playback.children[1].hidden = !paused
    for (const animation of terminal.contentDocument?.getAnimations() || []) {
      if (paused) animation.pause()
      else animation.play()
    }
  }

  function prepareRecording() {
    for (const animation of terminal.contentDocument.getAnimations()) {
      animation.currentTime = position
    }
    updatePlayback()
  }

  terminal.addEventListener("load", prepareRecording)
  if (terminal.contentDocument) prepareRecording()

  tabs.addEventListener("change", event => {
    selected = event.target
    selected.labels[0].scrollIntoView({ block: "nearest", inline: "nearest" })
    caption.querySelector("span").textContent = selected.dataset.description
    caption.querySelector("a").href = selected.dataset.guide
    position = paused ? Number(selected.dataset.poster) : 0
    terminal.setAttribute("aria-label", selected.dataset.description)
    terminal.data = selected.dataset.recording
  })

  playback.addEventListener("click", () => {
    paused = !paused
    updatePlayback()
  })

  function movePlayer(container, controls) {
    // Moving an embedded SVG reloads its document.
    position = terminal.contentDocument?.getAnimations()[0]?.currentTime ?? position
    container.append(terminal)
    controls.prepend(playback)
  }

  showcase.querySelector(".expand").addEventListener("click", () => {
    dialog.querySelector("#demo-title").textContent = selected.labels[0].textContent.trim()
    movePlayer(dialog.querySelector(".full-recording"), dialog.querySelector("form"))
    dialog.showModal()
  })

  dialog.addEventListener("close", () => movePlayer(frame, actions))
}
