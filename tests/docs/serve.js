const http = require('node:http')
const serve = require('sirv')('../../docs/site')

// Match the GitHub Pages subdirectory without exposing the repository.
http.createServer((request, response) => {
  if (!request.url.startsWith('/cjsh/')) return response.writeHead(404).end()
  request.url = request.url.slice('/cjsh'.length)
  serve(request, response)
}).listen(4173, '127.0.0.1')
