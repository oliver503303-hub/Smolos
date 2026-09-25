// A classic script (defer): runs after the document is parsed.
(function () {
  var el = document.getElementById('classic');
  el.textContent = 'classic script: ran (' + document.readyState + ')';
  window.appRan = true;
})();
