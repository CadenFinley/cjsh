# Run this file with: source hello.sh
greet() {
    echo "Hello, ${1:-cjsh}"
}

for name in browser WebAssembly; do
    greet "$name"
done
