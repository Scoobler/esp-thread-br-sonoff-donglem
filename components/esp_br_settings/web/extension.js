/* Application-owned WebUI compatibility layer. */
(function() {
  'use strict';
  function addLink(parent, href, label) {
    if (!parent || parent.querySelector('a[href="' + href + '"]')) return;
    var li = document.createElement('li');
    var a = document.createElement('a');
    a.href = href;
    a.textContent = label;
    li.appendChild(a);
    parent.appendChild(li);
  }
  function addNavigation() {
    var nav = document.getElementById('nav');
    if (!nav) return;
    var management = nav.querySelector('.nav-dropdown-menu');
    if (management) addLink(management, '/settings.html', 'Settings');
    var list = nav.querySelector('.nav-links');
    if (list && !list.querySelector('a[href="/radio.html"]')) {
      var li = document.createElement('li');
      var a = document.createElement('a');
      a.href = '/radio.html';
      a.textContent = 'Radio';
      li.appendChild(a);
      list.appendChild(li);
    }
    var current = location.pathname;
    var active = nav.querySelector('a[href="' + current + '"]');
    if (active) active.classList.add('active');
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', addNavigation);
  else addNavigation();
}());
