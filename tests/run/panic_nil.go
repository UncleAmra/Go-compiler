// expect-exit: 2
package main

import "fmt"

type N struct{ v int }

func main() {
	var p *N
	fmt.Println("before")
	fmt.Println(p.v)
}
