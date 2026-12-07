// ERROR 4: invalid recursive type T
package main

type T struct {
	next T
}

func main() {
}
